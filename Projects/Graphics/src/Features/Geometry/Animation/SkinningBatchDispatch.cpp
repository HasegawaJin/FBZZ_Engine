/// @file    SkinningBatchDispatch.cpp
/// @brief   スキニング要求を同じ形のものごとにまとめて Dispatch し、出力へ書き込めたことを確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "SkinningComputeInternal.hpp"
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <array>
#include <map>
#include <mutex>
#include <span>
#include <tuple>
#include <utility>

namespace fbzz::renderer::skinning_detail {

/// @brief 1 回のバッチ Dispatch で、メッシュ 1 体ぶんの処理内容を表す行。シェーダー側の構造体と同じ並びで、16 バイト固定。
struct SkinningRow {
    uint32_t boneOffset, outputIndex, boneCount, padding;  ///< 骨パレットの先頭位置・出力の番号・骨数・詰め物。
};
static_assert(sizeof(SkinningRow) == 16);

/// @brief 行データ用バッファを作るファクトリー。作成の試行と成功を数えるために、標準のファクトリーを包んでいる。
/// @note 元のファクトリーをそのまま呼び、作成の回数は実際の Create 呼び出しの場所で数える (プールの大きさからの推測はしない)。
struct SkinningRowBufferFactory {
    static constexpr size_t kMinCapacity=detail::DynamicBufferFactory<StructuredBufferTag>::kMinCapacity;  ///< 行データを置く動的バッファの最小容量 (要素数)。
    static ResourceHandle<StructuredBufferTag> Create(ResourceManager& resources,size_t capacity,uint32_t stride,Where where)
    {
        auto* trace=s_skinningWorkTrace;
        if (trace) {
            ++trace->backendRowPoolCreateAttempts;
        }
        const auto handle=detail::DynamicBufferFactory<StructuredBufferTag>::Create(resources,capacity,stride,where);
        if (trace && handle.IsValid()) {
            ++trace->backendRowPoolCreateSuccesses;
        }
        return handle;
    }
};

/// 組分けのキー。「同じ入力頂点・同じ頂点数・同じパレット」の要求は同じ組になり、組ごとに 1 回の Dispatch で複数のメッシュを Y 方向に並べて処理する。
using SkinningGroupKey = std::tuple<uint32_t,uint32_t,uint32_t,uint32_t,uint32_t>;

/// @brief スキニングのバッチが使い回す CPU 側キャッシュ。パレットと行のプールを持ち、どの ResourceManager・世代・窓口のものかを記録して、取り違えを防ぐ。
/// @note CPU 側のキャッシュ状態は、登録表・有限個の作業・その直列の解放で共有する。GPU 資源の所有は ResourceManager が持つ。
struct SkinningBatchCache {
    /// @note 呼び出し元は、直列の解放処理が終わるまでこの窓口を生かしておく (ReleaseSkinningRequestCaches が戻るまで)。
    const IRenderContext* facade = nullptr; ///< 同じキャッシュを使ってよい呼び出し元かを番地で照合するための、記録の窓口。
    IRenderResourceOperations* operations = nullptr; ///< 解放を同じ直列の列へ載せるための、同じデバイスの資源操作の窓口。
    ResourceEpoch epoch; ///< キャッシュを作った時点の ResourceManager の世代。
    bool transient = false;  ///< 一時的な作業の資源か。
    DynamicStructuredBufferPool palettePool;  ///< 骨パレットを置く動的バッファプール。
    DynamicBufferPool<StructuredBufferTag, SkinningRowBufferFactory> rowPool;  ///< 行データを置く動的バッファプール。
};

namespace {

/// キャッシュの登録表 (最大 16 件) と、それを守る mutex。複数スレッドから同時に取得・解放されうる。
std::mutex s_skinningCacheRegistryMutex;
std::array<std::shared_ptr<SkinningBatchCache>, 16> s_skinningCacheRegistry;

} // namespace

std::shared_ptr<SkinningBatchCache> AcquireSkinningBatchCache(IRenderContext& facade, IRenderResourceOperations& operations, ResourceManager& resources)
{
    // この ResourceManager 用のキャッシュを登録表から探して返す。同じ窓口・同じ世代のものがあれば使い回し、古い世代のものは捨てる。
    // 表が満杯などで登録できないときは「一時的」なキャッシュを作り、作業の終了後に捨てる。
    std::lock_guard lock(s_skinningCacheRegistryMutex);
    std::shared_ptr<SkinningBatchCache>* empty = nullptr;
    bool differentFacade = false;
    for (auto& entry : s_skinningCacheRegistry) {
        if (entry && entry->epoch.GetInstanceId() == resources.GetInstanceId()) {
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
    auto cache = std::make_shared<SkinningBatchCache>();
    cache->facade = &facade;
    cache->operations = &operations;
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
    std::shared_ptr<SkinningBatchCache> cache;
    {
        std::lock_guard lock(s_skinningCacheRegistryMutex);
        for (const auto& entry : s_skinningCacheRegistry) {
            if (entry && entry->epoch.GetInstanceId() == resources.GetInstanceId()) {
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

void ReleaseSkinningBatchCache(ResourceManager& resources)
{
    // 登録表からキャッシュを外し、持っているバッファの返却を、先に積まれた作業が終わった後に実行されるよう予約する。
    std::shared_ptr<SkinningBatchCache> cache;
    {
        std::lock_guard lock(s_skinningCacheRegistryMutex);
        for (auto& entry : s_skinningCacheRegistry) {
            if (entry && entry->epoch.GetInstanceId() == resources.GetInstanceId()) {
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
        if (!cache->epoch.IsCurrent(resources)) {
            return;
        }
        cache->palettePool.ReleaseAll(resources);
        cache->rowPool.ReleaseAll(resources);
    });
}

namespace {

/// @brief スキニング要求の頂点範囲とボーンパレットを実行直前に検証する。
/// @param[in] input スキニングに使う頂点・出力バッファとパレットの範囲。
/// @param[in,out] resources バッファの照会と、必要なら出力 UAV の取得に使う資源管理元。
/// @param[in] matrices GPU パレットを直接使わない要求のための CPU 側行列。
/// @return 入力を読み取れ、出力へ指定の頂点数を書き込める場合は true。
bool ValidRequest(const RenderSkinningInput& input, ResourceManager& resources,
    std::span<const math::Matrix4> matrices)
{
    // スキニング要求 1 件が、GPU に渡しても安全な内容かを確かめる。範囲外を読み書きすると GPU が不正な動作をするため、実行の直前に必ず検証する。
    // 入力 (スキニング前の頂点) と出力 (スキニング後の頂点) のバッファを取り出す。どちらかが無い、または頂点数が 0 なら実行できない。
    const auto* source = resources.Get(input.sourceVertices);
    const auto* output = resources.Get(input.outputVertices);
    if (!source || !output || !input.vertexCount) {
        return false;
    }

    // 入力と出力の頂点形式は異なるため、各形式で要求頂点数が収まることを確認する。
    const bool validSource = source->GetStride() == sizeof(SkinnedVertex)
        && source->GetElementCount() >= input.vertexCount
        && source->GetSize() / sizeof(SkinnedVertex) >= input.vertexCount;
    if (!validSource) {
        return false;
    }
    const bool validOutput = output->GetStride() == sizeof(Vertex)
        && output->GetSize() / sizeof(Vertex) >= input.vertexCount;
    if (!validOutput || output->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }

    // GPU パレットを直接指す場合と、CPU 行列配列を転送する場合で参照範囲を確認する。
    // 骨パレット (各骨の変換行列) の範囲を確かめる。GPU 上のパレットを直接指す場合は、その中に boneOffset から boneCount 個が収まるかを見る。
    if (input.gpuBonePalette) {
        const auto* palette = resources.Get(input.bonePalette);
        return palette && input.boneCount && palette->GetStride() == sizeof(math::Matrix4)
            && input.boneOffset <= palette->GetElementCount()
            && input.boneCount <= palette->GetElementCount() - input.boneOffset
            && palette->GetSize() / sizeof(math::Matrix4) >= palette->GetElementCount();
    }
    // CPU 側の行列配列を GPU へ転送して使う場合は、配列の範囲に収まるかを見る。
    if (input.boneCount) {
        return input.boneOffset <= matrices.size() && input.boneCount <= matrices.size() - input.boneOffset;
    }
    const auto* palette = resources.Get(input.bonePalette);
    return palette && palette->GetStride() == sizeof(math::Matrix4) && palette->GetElementCount()
        && palette->GetSize() / sizeof(math::Matrix4) >= palette->GetElementCount();
}

/// @brief 要求とそのパレットから、組分けのキーを作る。
SkinningGroupKey MakeSkinningGroupKey(const RenderSkinningInput& input, ResourceHandle<StructuredBufferTag> palette)
{
    return {input.sourceVertices.id, input.sourceVertices.gen, input.vertexCount, palette.id, palette.gen};
}

/// @brief 要求を単独で Dispatch するしかないか。シェーダーやパレットが無い・骨が無い・頂点数が 1 回の Dispatch の X 方向の上限を超える要求。
/// @note 頂点数の上限 65535 * 64 は、Dispatch の X 方向のグループ数の上限から来ている。
bool NeedsSingleDispatch(const RenderSkinningInput& input, ResourceHandle<ShaderTag> shader, ResourceHandle<StructuredBufferTag> palette)
{
    return !shader.IsValid() || !palette.IsValid() || !input.boneCount || input.vertexCount > 65535u * 64u;
}

bool ConfirmSkinningWrite(SkinningBatchWork& work, size_t index, ResourceManager& resources)
{
    // 出力バッファの内容の版番号が Dispatch 前より進んだかを見て、GPU への書き込みが記録されたことを確かめる。記録されたかどうかを receipt (受領票) に残す。
    auto& receipt = work.receipt.writes[index];
    const auto* output = resources.Get(receipt.output);
    receipt.resultingVersion = output ? output->GetContentVersion() : 0;
    receipt.recorded = receipt.resultingVersion > receipt.previousVersion;
    return receipt.recorded;
}

/// @brief 骨パレットを GPU へ転送した回数とバイト数を、作業の集計と計測へ足す。
void CountPaletteUpload(SkinningBatchWork& work, uint64_t bytes)
{
    work.paletteBytes += bytes;
    ++work.paletteUploads;
    if (work.traceEnabled) {
        ++work.trace.bonePaletteUploadCalls;
        work.trace.bonePaletteUploadBytes += bytes;
    }
}

void DispatchSingleRequest(size_t index, SkinningBatchWork& work, IRenderContext& facade, ResourceManager& resources)
{
    // 要求 1 件を、バッチ化せずに単独で Dispatch (コンピュートシェーダーの実行) する。
    // まとめて処理できない要求 (パレットが無い・頂点が多すぎるなど) や、バッチの Dispatch が失敗したときの代替として使う。
    // 骨行列が CPU 側にある場合は、プールから GPU バッファを借りて行列を書き込む。GPU 上のパレットを使う場合は何もしない。
    const auto& input = work.requests[index];
    auto palette = input.bonePalette;
    if (input.boneCount && !input.gpuBonePalette) {
        palette = work.cache->palettePool.Acquire(resources, input.boneCount, sizeof(math::Matrix4));
        if (!palette.IsValid()) {
            return;
        }
        resources.Update(palette, work.matrices.data() + input.boneOffset, input.boneCount * sizeof(math::Matrix4));
        CountPaletteUpload(work, input.boneCount * sizeof(math::Matrix4));
    }
    // シェーダーの定数バッファへ頂点数とパレット先頭位置を書く。16 バイト (uint 4 つ) に揃えるのは定数バッファの最小単位に合わせるため。
    const uint32_t constants[4] = {input.vertexCount, input.gpuBonePalette ? input.boneOffset : 0u, 0, 0};
    resources.Update(work.constants, constants, sizeof(constants));
    // コンピュート呼び出しの内容を組み立てる。入力頂点と骨パレットは SRV (読み取り専用)、出力頂点は UAV (書き込み可能) として渡す。
    ComputeCall call;
    call.shader = work.computeShader;
    call.constantBuffers[cb::SKIN_COMPUTE] = work.constants;
    call.srvBuffers[srv::SKIN_SRC_VERTICES] = input.sourceVertices;
    call.srvBuffers[srv::SKIN_BONES] = palette;
    call.uavVertexBuffer = input.outputVertices;
    // シェーダーは 1 グループ 64 スレッドなので、頂点数を 64 で切り上げた数のグループを起動する。
    call.dispatchX = (input.vertexCount - 1u) / 64u + 1u;
    if (work.traceEnabled) {
        ++work.trace.backendDispatchAttempts;
    }
    if (!facade.TryDispatch(call, resources) || !ConfirmSkinningWrite(work, index, resources)) {
        return;
    }
    ++work.dispatches;
    work.vertices += input.vertexCount;
    if (work.traceEnabled) {
        ++work.trace.backendDispatchSuccesses;
        work.trace.backendDispatchedVertexCount += input.vertexCount;
    }
}

/// @brief 作業を積んだ時点と今とで、ResourceManager・世代・フレームが同じで、必要な資源が残っているか。変わっていたら古い入力なので false。
bool IsBatchWorkCurrent(const SkinningBatchWork& work, ResourceManager& resources)
{
    return work.receipt.resourceEpoch.IsCurrent(resources)
        && work.receipt.resourceFrame == resources.Lifetime().FrameStamp() && resources.Get(work.computeShader) && resources.Get(work.constants);
}

/// @brief 登録表が満杯で一時キャッシュを使った場合は、作業の終わりにプールを返す。範囲を抜けるときに自動で返すため、小さな構造体のデストラクターを使う。
struct TransientPoolScope {
    SkinningBatchWork& work;  ///< 作業の対象。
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
void RecordWriteVersions(SkinningBatchWork& work, ResourceManager& resources)
{
    work.receipt.writes.reserve(work.requests.size());
    for (const auto& input : work.requests) {
        const auto* output = resources.Get(input.outputVertices);
        work.receipt.writes.push_back({input.outputVertices, output ? output->GetContentVersion() : 0, 0, false});
    }
}

/// @brief 骨行列をまとめて 1 つの GPU バッファへ転送し、そのパレットを返す。バッチ用シェーダーが無い・行列が無い・確保に失敗したときは空を返す。
ResourceHandle<StructuredBufferTag> UploadBatchPalette(SkinningBatchWork& work, ResourceManager& resources, ResourceHandle<ShaderTag> shader)
{
    if (!shader.IsValid() || work.matrices.empty()) {
        return {};
    }
    const auto palette = work.cache->palettePool.Acquire(resources, work.matrices.size(), sizeof(math::Matrix4));
    if (palette.IsValid()) {
        const uint64_t bytes = work.matrices.size() * sizeof(math::Matrix4);
        resources.Update(palette, work.matrices.data(), bytes);
        CountPaletteUpload(work, bytes);
    }
    return palette;
}

/// @brief バッチ Dispatch するときの共通の入力と、組をまたいで使い回す作業領域。
struct SkinningBatch {
    SkinningBatchWork& work;  ///< 作業の対象。
    IRenderContext& facade;  ///< レンダーコンテキスト。
    ResourceManager& resources;  ///< 資源管理器。
    ResourceHandle<ShaderTag> shader;  ///< バッチ用シェーダー。空なら単独 Dispatch だけを使う。
    ResourceHandle<StructuredBufferTag> palette;  ///< 骨パレット。
    std::vector<SkinningRow> rows;  ///< 組ごとに空にして使い回す行データ。
    ComputeCall call;  ///< 組ごとに作り直しながら使い回す Dispatch の内容。
};
using RequestGroup = std::vector<size_t>;

/// @brief 不正な要求は飛ばし、バッチにできない要求は単独で Dispatch し、できるものは組へ入れる。
void GroupRequests(SkinningBatch& batch, std::map<SkinningGroupKey, RequestGroup>& groups)
{
    auto& work = batch.work;
    for (size_t index = 0; index < work.requests.size(); ++index) {
        const auto& input = work.requests[index];
        if (!ValidRequest(input, batch.resources, work.matrices)) {
            continue;
        }
        const auto inputPalette = input.gpuBonePalette ? input.bonePalette : batch.palette;
        if (NeedsSingleDispatch(input, batch.shader, inputPalette)) {
            DispatchSingleRequest(index, work, batch.facade, batch.resources);
            continue;
        }
        groups[MakeSkinningGroupKey(input, inputPalette)].push_back(index);
    }
}

/// @brief 組の [start, start + count) 件ぶんの行・出力の一覧・入力を batch.call へ用意する。出力の UAV が無い要求があれば false。
bool FillBatchRows(SkinningBatch& batch, const RequestGroup& group, size_t start, size_t count)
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
bool TryDispatchRows(SkinningBatch& batch, bool rowsReady, const RenderSkinningInput& first, size_t count)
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
void DispatchGroup(SkinningBatch& batch, const RequestGroup& group, size_t start, size_t count)
{
    auto& work = batch.work;
    const auto& first = work.requests[group[start]];
    const bool rowsReady = FillBatchRows(batch, group, start, count);
    if (!TryDispatchRows(batch, rowsReady, first, count)) {
        for (size_t offset = start; offset < start + count; ++offset) {
            DispatchSingleRequest(group[offset], work, batch.facade, batch.resources);
        }
        return;
    }
    // 組の全出力の書き込みが記録されたことを確かめてから成功とする。
    bool allWritten = true;
    for (size_t offset = start; offset < start + count; ++offset) {
        allWritten &= ConfirmSkinningWrite(work, group[offset], batch.resources);
    }
    if (!allWritten) {
        return;
    }
    const uint64_t vertices = static_cast<uint64_t>(count) * first.vertexCount;
    ++work.dispatches;
    work.vertices += vertices;
    if (work.traceEnabled) {
        ++work.trace.backendDispatchSuccesses;
        work.trace.backendDispatchedVertexCount += vertices;
    }
}

} // namespace

void RunSkinningBatch(SkinningBatchWork& work, IRenderContext& facade, ResourceManager& resources)
{
    // バッチ処理の本体。ExecuteResourceOperation により資源操作用の直列の列で実行される。
    // 流れは、パレットの転送 → 組分け → 行を作って Dispatch → 失敗した組は 1 件ずつ単独で処理し直す → 書き込みの確認。
    if (!IsBatchWorkCurrent(work, resources)) {
        return;
    }
    const TransientPoolScope transientPools{work, resources};
    skinning_trace_detail::RequestCounterScope traceScope(work.traceEnabled ? &work.trace : nullptr);
    RecordWriteVersions(work, resources);
    const auto shader = resources.Get(work.batchShader) ? work.batchShader : ResourceHandle<ShaderTag>{};
    SkinningBatch batch{work, facade, resources, shader, UploadBatchPalette(work, resources, shader)};
    batch.call.shader = shader;
    batch.call.constantBuffers[cb::SKIN_COMPUTE] = work.constants;
    std::map<SkinningGroupKey, RequestGroup> groups;
    // コンピュートの連続実行を開始する。区間の終わりにまとめて UAV バリア (書き込み完了を待つ印) を入れ、1 回ごとに待たないようにする。
    facade.BeginComputeBatch();
    const EndBatchScope endBatch{facade};
    GroupRequests(batch, groups);
    for (const auto& [key, group] : groups) {
        // D3D12 は Dispatch の Y 方向のグループ数が 65535 までなので、組を 65535 件ずつに分ける。分けても各要求の出力は別々のまま保たれる。
        /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-dispatch Dispatch limits.
        for (size_t start = 0; start < group.size(); start += 65535u) {
            DispatchGroup(batch, group, start, (std::min)(group.size() - start, size_t{65535}));
        }
    }
}

void AddSkinningCounters(skinning_trace_detail::RequestCounters& destination, const skinning_trace_detail::RequestCounters& source)
{
    // 描画スレッドで数えた計測値を、呼び出し元の計測カウンターへ足し込む。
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
