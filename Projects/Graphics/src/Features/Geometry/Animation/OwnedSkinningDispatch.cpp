/// @file    OwnedSkinningDispatch.cpp
/// @brief   スキニングの所有経路: 作業スレッドで骨パレットと行を用意してバッチ Dispatch し、結果の確認と資源の解放を直列に行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "SkinningComputeInternal.hpp"
#include <Graphics/Features/Geometry/Animation/SkinningComputePass.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/SkinningTrace.hpp>
#include "../../../RHI/Geometry/OwnedSkinningBatch.hpp"
#include <Core/Logger/Logger.hpp>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Features/Geometry/Animation/BakedBoneReplay.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <algorithm>
#include <map>
#include <tuple>
#include <vector>
namespace fbzz::renderer::skinning_detail {

/// @brief 所有経路用の CPU 側キャッシュ。パレットと行のプールを持ち、どの ResourceManager・世代・窓口のものかを記録して、取り違えを防ぐ。
/// @note CPU 側のキャッシュ状態は、登録表・有限個の作業・その直列の解放で共有する。GPU 資源の所有は ResourceManager が持つ。
struct OwnedSkinningCache {
    /// @note 呼び出し元は、直列の解放処理が終わるまでこの窓口を生かしておく (ReleaseSkinningRequestCaches が戻るまで)。
    const IRenderContext* facade = nullptr; ///< 同じキャッシュを使ってよい呼び出し元かを番地で照合するための、記録の窓口。
    IRenderResourceOperations* operations = nullptr; ///< 解放を同じ直列の列へ載せるための、同じデバイスの資源操作の窓口。
    uint64_t owner = 0;  ///< 所有者の識別子。
    ResourceEpoch epoch; ///< キャッシュを作った時点の ResourceManager の世代。
    bool transient = false;  ///< 一時的な作業の資源か。
    DynamicStructuredBufferPool palettePool;  ///< 骨パレットを置く動的バッファプール。
    DynamicBufferPool<StructuredBufferTag, SkinningRowBufferFactory> rowPool;  ///< 行データを置く動的バッファプール。
};

namespace {

/// 所有キャッシュの登録表 (最大 16 件) と、それを守る mutex。複数スレッドから同時に取得・解放されうる。
std::mutex s_ownedCacheRegistryMutex;
std::array<std::shared_ptr<OwnedSkinningCache>, 16> s_ownedCacheRegistry;

} // namespace

std::shared_ptr<OwnedSkinningCache> AcquireOwnedSkinningCache(IRenderContext& facade, IRenderResourceOperations& operations, ResourceManager& resources)
{
    // この ResourceManager 用のキャッシュを登録表から探して返す。同じ窓口・同じ世代のものがあれば使い回し、古い世代のものは捨てる。
    // 表が満杯などで登録できないときは「一時的」なキャッシュを作り、作業の終了後に捨てる。
    std::lock_guard lock(s_ownedCacheRegistryMutex);
    std::shared_ptr<OwnedSkinningCache>* empty = nullptr;
    bool differentFacade = false;
    for (auto& entry : s_ownedCacheRegistry) {
        if (entry && entry->owner == resources.GetInstanceId()) {
            if (entry->epoch.IsCurrent(resources) && entry->facade == &facade) {
                return entry;
            }
            if (!entry->epoch.IsCurrent(resources)) {
                entry.reset();
            }
            else {
                differentFacade = true;
            }
        }
        if (!entry && !empty) {
            empty = &entry;
        }
    }
    auto cache = std::make_shared<OwnedSkinningCache>();
    cache->facade = &facade;
    cache->operations = &operations;
    cache->owner = resources.GetInstanceId();
    cache->epoch = resources.Lifetime().CurrentEpoch();
    cache->transient = differentFacade || empty == nullptr;
    if (!cache->transient) {
        *empty = cache;
    }
    return cache;
}


void UpdateTransientSkinningPools(ResourceManager& resources, bool restore)
{
    // 登録表をロックしたままバッファを返さない。処理中に必要な参照だけを持ち出す。
    std::shared_ptr<OwnedSkinningCache> cache;
    {
        std::lock_guard lock(s_ownedCacheRegistryMutex);
        for (const auto& entry : s_ownedCacheRegistry) {
            if (entry && entry->owner == resources.GetInstanceId()) {
                cache = entry;
                break;
            }
        }
    }
    if (!cache || !cache->epoch.IsCurrent(resources)) {
        return;
    }
    if (restore) {
        cache->palettePool.RestoreCapacity(resources);
        cache->rowPool.RestoreCapacity(resources);
    } else {
        cache->palettePool.MarkCapacity();
        cache->rowPool.MarkCapacity();
    }
}

void ReleaseOwnedSkinningCache(ResourceManager& resources)
{
    // 登録表からキャッシュを外し、持っているバッファの返却を、先に積まれた作業が終わった後に実行されるよう予約する。
    std::shared_ptr<OwnedSkinningCache> cache;
    {
        std::lock_guard lock(s_ownedCacheRegistryMutex);
        for (auto& entry : s_ownedCacheRegistry) {
            if (entry && entry->owner == resources.GetInstanceId()) {
                cache = std::move(entry);
                break;
            }
        }
    }
    if (!cache || !cache->epoch.IsCurrent(resources)) {
        return;
    }
    // 返却の予約中は登録表の mutex を持たない。持ったまま同期待ちに入ると、ほかのスレッドと互いに待ち合ってしまうため。
    cache->operations->ExecuteResourceOperation([cache, &resources] {
        if (cache->owner != resources.GetInstanceId() || !cache->epoch.IsCurrent(resources)) {
            return;
        }
        cache->palettePool.ReleaseAll(resources);
        cache->rowPool.ReleaseAll(resources);
    });
}

namespace {

bool ConfirmOwnedSkinningWrite(OwnedSkinningWork& work, size_t index, ResourceManager& resources)
{
    // 出力バッファの内容の版番号が Dispatch 前より進んだかを見て、GPU への書き込みが記録されたことを確かめる。記録されたかどうかを receipt (受領票) に残す。
    auto& receipt = work.receipt.writes[index];
    const auto* output = resources.Get(receipt.output);
    receipt.resultingVersion = output ? output->GetContentVersion() : 0;
    receipt.recorded = receipt.resultingVersion > receipt.previousVersion;
    return receipt.recorded;
}

void LogOwnedSkinningSuccess(const OwnedSkinningWork& work)
{
    // 所有経路が実際に動いたことを、最初の 1 回だけログへ出す。比較実験で経路の確認に使う。
    static std::atomic<bool> logged{false};
    // 本物の Dispatch が成功し、記録した版番号が進んだときだけ出す。GPU の完了 (フェンス) までは待たない。
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        FBZZ_LOG_INFO("OwnedSkinningBatch path=owned selected=1 work=1 dispatch=1 resourceFrame=%llu", static_cast<unsigned long long>(work.receipt.resourceFrame));
    }
}

/// @brief 骨パレットを GPU へ転送した回数とバイト数を、作業の集計と計測へ足す。
void CountOwnedPaletteUpload(OwnedSkinningWork& work, uint64_t bytes)
{
    work.paletteBytes += bytes;
    ++work.paletteUploads;
    if (work.traceEnabled) {
        ++work.trace.bonePaletteUploadCalls;
        work.trace.bonePaletteUploadBytes += bytes;
    }
}

void DispatchOwnedSkinningOne(size_t index, OwnedSkinningWork& work, IRenderContext& facade, ResourceManager& resources)
{
    // 所有経路での単独 Dispatch。DispatchOne と同じ処理だが、描画スレッドの文脈の代わりに作業用の構造体と窓口を使い、書き込みの記録も確認する。
    const auto& input = work.requests[index];
    auto palette = input.bonePalette;
    if (input.boneCount && !input.gpuBonePalette) {
        palette = work.cache->palettePool.Acquire(resources, input.boneCount, sizeof(math::Matrix4));
        if (!palette.IsValid()) {
            return;
        }
        resources.Update(palette, work.matrices.data() + input.boneOffset, input.boneCount * sizeof(math::Matrix4));
        CountOwnedPaletteUpload(work, input.boneCount * sizeof(math::Matrix4));
    }
    const uint32_t constants[4] = {input.vertexCount, input.gpuBonePalette ? input.boneOffset : 0u, 0, 0};
    resources.Update(work.constants, constants, sizeof(constants));
    ComputeCall call;
    call.shader = work.computeShader;
    call.constantBuffers[cb::SKIN_COMPUTE] = work.constants;
    call.srvBuffers[srv::SKIN_SRC_VERTICES] = input.sourceVertices;
    call.srvBuffers[srv::SKIN_BONES] = palette;
    call.uavVertexBuffer = input.outputVertices;
    call.dispatchX = (input.vertexCount - 1u) / 64u + 1u;
    if (work.traceEnabled) {
        ++work.trace.backendDispatchAttempts;
    }
    if (!facade.TryDispatch(call, resources) || !ConfirmOwnedSkinningWrite(work, index, resources)) {
        return;
    }
    LogOwnedSkinningSuccess(work);
    ++work.dispatches;
    work.vertices += input.vertexCount;
    if (work.traceEnabled) {
        ++work.trace.backendDispatchSuccesses;
        work.trace.backendDispatchedVertexCount += input.vertexCount;
    }
}

/// @brief 作業を積んだ時点と今とで、ResourceManager・世代・フレームが同じで、必要な資源が残っているか。変わっていたら古い入力なので false。
bool IsOwnedWorkCurrent(const OwnedSkinningWork& work, ResourceManager& resources)
{
    return work.receipt.resourceInstance == resources.GetInstanceId() && work.receipt.resourceEpoch.IsCurrent(resources)
        && work.receipt.resourceFrame == resources.Lifetime().FrameStamp() && resources.Get(work.computeShader) && resources.Get(work.constants);
}

/// @brief 登録表が満杯で一時キャッシュを使った場合は、作業の終わりにプールを返す。範囲を抜けるときに自動で返すため、小さな構造体のデストラクターを使う。
struct TransientPoolScope {
    OwnedSkinningWork& work;  ///< 作業の対象。
    ResourceManager& resources;  ///< 資源管理器。
    ~TransientPoolScope()
    {
        if (!work.cache->transient || !work.cache->epoch.IsCurrent(resources)) {
            return;
        }
        work.cache->palettePool.ReleaseAll(resources);
        work.cache->rowPool.ReleaseAll(resources);
    }
};

/// @brief 全行が弾かれた場合でも、必ず EndComputeBatch を呼んで UAV バリアを閉じるために、デストラクターで呼ぶ。
struct EndBatchScope {
    IRenderContext& facade;  ///< レンダーコンテキスト。
    ~EndBatchScope() { facade.EndComputeBatch(); }
};

/// @brief 出力ごとに、Dispatch 前の内容の版番号を控える。後で版番号が進んだかで、書き込みを確認する。
void RecordOwnedWriteVersions(OwnedSkinningWork& work, ResourceManager& resources)
{
    work.receipt.writes.reserve(work.requests.size());
    for (const auto& input : work.requests) {
        const auto* output = resources.Get(input.outputVertices);
        work.receipt.writes.push_back({input.outputVertices, output ? output->GetContentVersion() : 0, 0, false});
    }
}

/// @brief 骨行列をまとめて 1 つの GPU バッファへ転送し、そのパレットを返す。バッチ用シェーダーが無い・行列が無い・確保に失敗したときは空を返す。
ResourceHandle<StructuredBufferTag> UploadOwnedPalette(OwnedSkinningWork& work, ResourceManager& resources, ResourceHandle<ShaderTag> shader)
{
    if (!shader.IsValid() || work.matrices.empty()) {
        return {};
    }
    const auto palette = work.cache->palettePool.Acquire(resources, work.matrices.size(), sizeof(math::Matrix4));
    if (palette.IsValid()) {
        const uint64_t bytes = work.matrices.size() * sizeof(math::Matrix4);
        resources.Update(palette, work.matrices.data(), bytes);
        CountOwnedPaletteUpload(work, bytes);
    }
    return palette;
}

/// @brief 所有経路でバッチ Dispatch するときの共通の入力と、組をまたいで使い回す作業領域。
struct OwnedBatch {
    OwnedSkinningWork& work;  ///< 作業の対象。
    IRenderContext& facade;  ///< レンダーコンテキスト。
    ResourceManager& resources;  ///< 資源管理器。
    ResourceHandle<ShaderTag> shader;  ///< バッチ用シェーダー。空なら単独 Dispatch だけを使う。
    ResourceHandle<StructuredBufferTag> palette;  ///< 骨パレット。
    std::vector<SkinningRow> rows;  ///< 組ごとに空にして使い回す行データ。
    ComputeCall call;  ///< 組ごとに作り直しながら使い回す Dispatch の内容。
};
using OwnedGroup = std::vector<size_t>;

/// @brief 不正な要求は飛ばし、バッチにできない要求は単独で Dispatch し、できるものは組へ入れる。
void GroupOwnedRequests(OwnedBatch& batch, std::map<SkinningGroupKey, OwnedGroup>& groups)
{
    auto& work = batch.work;
    for (size_t index = 0; index < work.requests.size(); ++index) {
        const auto& input = work.requests[index];
        if (!ValidRequest(input, batch.resources, work.matrices)) {
            continue;
        }
        const auto inputPalette = input.gpuBonePalette ? input.bonePalette : batch.palette;
        if (NeedsSingleDispatch(input, batch.shader, inputPalette)) {
            DispatchOwnedSkinningOne(index, work, batch.facade, batch.resources);
            continue;
        }
        groups[MakeSkinningGroupKey(input, inputPalette)].push_back(index);
    }
}

/// @brief 組の [start, start + count) 件ぶんの行・出力の一覧・入力を batch.call へ用意する。出力の UAV が無い要求があれば false。
bool FillOwnedRows(OwnedBatch& batch, const OwnedGroup& group, size_t start, size_t count)
{
    auto& call = batch.call;
    const auto& first = batch.work.requests[group[start]];
    batch.rows.clear();
    batch.rows.reserve(count);
    call.indirectWriteVertexBuffers.clear();
    call.indirectWriteVertexBuffers.reserve(count);
    call.srvBuffers[srv::SKIN_ROWS] = {};
    call.srvBuffers[srv::SKIN_SRC_VERTICES] = first.sourceVertices;
    call.srvBuffers[srv::SKIN_BONES] = first.gpuBonePalette ? first.bonePalette : batch.palette;
    for (size_t offset = start; offset < start + count; ++offset) {
        const auto& input = batch.work.requests[group[offset]];
        const auto* output = batch.resources.Get(input.outputVertices);
        if (!output || output->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
            return false;
        }
        batch.rows.push_back({input.boneOffset, output->GetBindlessUavIndex(), input.boneCount, 0});
        call.indirectWriteVertexBuffers.push_back(input.outputVertices);
    }
    return true;
}

/// @brief 行バッファを借りて、行・定数を書き込み、組を 1 回で Dispatch する。行を用意できなかったときも false。
bool TryDispatchOwnedRows(OwnedBatch& batch, bool rowsReady, const RenderSkinningInput& first, size_t count)
{
    auto& work = batch.work;
    auto& call = batch.call;
    const uint64_t createsBefore = work.trace.backendRowPoolCreateAttempts;
    if (rowsReady) {
        call.srvBuffers[srv::SKIN_ROWS] = work.cache->rowPool.Acquire(batch.resources, batch.rows.size(), sizeof(SkinningRow));
    }
    if (work.traceEnabled && call.srvBuffers[srv::SKIN_ROWS].IsValid() && work.trace.backendRowPoolCreateAttempts == createsBefore) {
        ++work.trace.backendRowPoolReuses;
    }
    if (!call.srvBuffers[srv::SKIN_ROWS].IsValid()) {
        return false;
    }
    batch.resources.Update(call.srvBuffers[srv::SKIN_ROWS], batch.rows.data(), batch.rows.size() * sizeof(SkinningRow));
    const uint32_t constants[4] = {first.vertexCount, static_cast<uint32_t>(count), 0, 0};
    batch.resources.Update(work.constants, constants, sizeof(constants));
    call.dispatchX = (first.vertexCount - 1u) / 64u + 1u;
    call.dispatchY = static_cast<uint32_t>(count);
    if (work.traceEnabled) {
        ++work.trace.backendDispatchAttempts;
    }
    return batch.facade.TryDispatch(call, batch.resources);
}

/// @brief 組の [start, start + count) 件を 1 回の Dispatch で処理する。失敗したら 1 件ずつ単独で処理し直し、成功したら全出力の書き込みを確かめて集計する。
void DispatchOwnedGroup(OwnedBatch& batch, const OwnedGroup& group, size_t start, size_t count)
{
    auto& work = batch.work;
    const auto& first = work.requests[group[start]];
    const bool rowsReady = FillOwnedRows(batch, group, start, count);
    if (!TryDispatchOwnedRows(batch, rowsReady, first, count)) {
        for (size_t offset = start; offset < start + count; ++offset) {
            DispatchOwnedSkinningOne(group[offset], work, batch.facade, batch.resources);
        }
        return;
    }
    // 組の全出力の書き込みが記録されたことを確かめてから成功とする。
    bool allWritten = true;
    for (size_t offset = start; offset < start + count; ++offset) {
        allWritten &= ConfirmOwnedSkinningWrite(work, group[offset], batch.resources);
    }
    if (!allWritten) {
        return;
    }
    LogOwnedSkinningSuccess(work);
    const uint64_t vertices = static_cast<uint64_t>(count) * first.vertexCount;
    ++work.dispatches;
    work.vertices += vertices;
    if (work.traceEnabled) {
        ++work.trace.backendDispatchSuccesses;
        work.trace.backendDispatchedVertexCount += vertices;
    }
}

} // namespace

void RunOwnedSkinningWork(OwnedSkinningWork& work, IRenderContext& facade, ResourceManager& resources)
{
    // 所有経路のバッチ処理の本体。ExecuteResourceOperation により資源操作用の直列の列で実行される。
    // 中身は標準経路と同じ流れ (パレット転送 → 組分け → 行を作って Dispatch → 失敗時は単独へ) で、書き込みの確認が加わる。
    if (!IsOwnedWorkCurrent(work, resources)) {
        return;
    }
    const TransientPoolScope transientPools{work, resources};
    skinning_trace_detail::RequestCounterScope traceScope(work.traceEnabled ? &work.trace : nullptr);
    RecordOwnedWriteVersions(work, resources);
    const auto shader = resources.Get(work.batchShader) ? work.batchShader : ResourceHandle<ShaderTag>{};
    OwnedBatch batch{work, facade, resources, shader, UploadOwnedPalette(work, resources, shader)};
    batch.call.shader = shader;
    batch.call.constantBuffers[cb::SKIN_COMPUTE] = work.constants;
    std::map<SkinningGroupKey, OwnedGroup> groups;
    facade.BeginComputeBatch();
    const EndBatchScope endBatch{facade};
    GroupOwnedRequests(batch, groups);
    for (const auto& [key, group] : groups) {
        /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-dispatch Dispatch limits.
        for (size_t start = 0; start < group.size(); start += 65535u) {
            DispatchOwnedGroup(batch, group, start, (std::min)(group.size() - start, size_t{65535}));
        }
    }
}

void AddOwnedSkinningCounters(skinning_trace_detail::RequestCounters& destination, const skinning_trace_detail::RequestCounters& source)
{
    // 作業スレッドで数えた計測値を、呼び出し元の計測カウンターへ足し込む。
    destination.bonePaletteUploadCalls += source.bonePaletteUploadCalls;
    destination.bonePaletteUploadBytes += source.bonePaletteUploadBytes;
    destination.backendRowPoolCreateAttempts += source.backendRowPoolCreateAttempts;
    destination.backendRowPoolCreateSuccesses += source.backendRowPoolCreateSuccesses;
    destination.backendRowPoolReuses += source.backendRowPoolReuses;
    destination.backendDispatchAttempts += source.backendDispatchAttempts;
    destination.backendDispatchSuccesses += source.backendDispatchSuccesses;
    destination.backendDispatchedVertexCount += source.backendDispatchedVertexCount;
}

} // namespace fbzz::renderer::skinning_detail
