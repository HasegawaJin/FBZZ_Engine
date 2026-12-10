/// @file    SkinningComputePass.cpp
/// @brief   スキニングをコンピュートシェーダーで実行する。ボーン行列の転送はまとめて行い、メッシュごとにディスパッチする。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputePass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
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
namespace fbzz::renderer {
namespace {
/// 計測用のカウンターへのポインター。スレッドごとに持ち、計測を有効にしたスレッドだけが値を持つ。
thread_local skinning_trace_detail::RequestCounters* s_skinningWorkTrace=nullptr;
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

/// @brief コンピュートスキニングの実行が ResourceManager ごとに 1 つ持つ、パレットと行の貸出プールの持ち主。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、Reset では ReleaseResources でプールを返す。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
struct SkinningPassPools final : IGpuResourceOwner {
    DynamicStructuredBufferPool palettePool; ///< ボーンパレットの貸出元。
    DynamicBufferPool<StructuredBufferTag,SkinningRowBufferFactory> rowPool; ///< スキニング行の貸出元。

    void CreateResources(ResourceManager&) override {}

    void ReleaseResources(ResourceManager& resources) override
    {
        // ResourceManager のリセット時に、プールが持つバッファをすべて返す。
        palettePool.ReleaseAll(resources);
        rowPool.ReleaseAll(resources);
    }
};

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

void DispatchOne(const RenderSkinningInput& input, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 要求 1 件を、バッチ化せずに単独で Dispatch (コンピュートシェーダーの実行) する。
    // まとめて処理できない要求 (パレットが無い・頂点が多すぎるなど) や、バッチの Dispatch が失敗したときの代替として使う。
    auto* trace=s_skinningWorkTrace;
    // 骨行列が CPU 側にある場合は、プールから GPU バッファを借りて行列を書き込む。GPU 上のパレットを使う場合は何もしない。
    auto palette = input.bonePalette;
    if (input.boneCount && !input.gpuBonePalette) {
        palette = ctx.resources.Lifetime().AcquireOwnedSystem<SkinningPassPools>().palettePool.Acquire(ctx.resources, input.boneCount, sizeof(math::Matrix4));
        if (!palette.IsValid()) {
            return;
        }
        ctx.resources.Update(palette, ctx.skinningMatrices.data() + input.boneOffset,
            input.boneCount * sizeof(math::Matrix4));
        if (trace) {
            ++trace->bonePaletteUploadCalls;
            trace->bonePaletteUploadBytes += input.boneCount * sizeof(math::Matrix4);
        }
        out.statsSkinningPaletteUploadBytes += input.boneCount * sizeof(math::Matrix4);
        ++out.statsSkinningPaletteUploads;
    }
    // シェーダーの定数バッファへ頂点数とパレット先頭位置を書く。16 バイト (uint 4 つ) に揃えるのは定数バッファの最小単位に合わせるため。
    const uint32_t constants[4] = {input.vertexCount, input.gpuBonePalette ? input.boneOffset : 0u, 0, 0};
    ctx.resources.Update(ctx.handles.skinningCB, constants, sizeof(constants));
    // コンピュート呼び出しの内容を組み立てる。入力頂点と骨パレットは SRV (読み取り専用)、出力頂点は UAV (書き込み可能) として渡す。
    ComputeCall call;
    call.shader = ctx.handles.skinningComputeCS;
    call.constantBuffers[cb::SKIN_COMPUTE] = ctx.handles.skinningCB;
    call.srvBuffers[srv::SKIN_SRC_VERTICES] = input.sourceVertices;
    call.srvBuffers[srv::SKIN_BONES] = palette;
    call.uavVertexBuffer = input.outputVertices;
    // シェーダーは 1 グループ 64 スレッドなので、頂点数を 64 で切り上げた数のグループを起動する。
    call.dispatchX = (input.vertexCount - 1u) / 64u + 1u;
    if (trace) {
        ++trace->backendDispatchAttempts;
    }
    // コマンドリストへ Dispatch を積む。成功したときだけ統計を増やす。
    if (ctx.commands.TryDispatch(call, ctx.resources)) {
        if (trace) {
            ++trace->backendDispatchSuccesses;
            trace->backendDispatchedVertexCount += input.vertexCount;
        }
        ++out.statsSkinningDispatchCount;
        out.statsSkinningVertexCount += input.vertexCount;
    }
}
}

skinning_trace_detail::RequestCounters* skinning_trace_detail::ExchangeRequestCounters(RequestCounters* counters)
{
    // 計測カウンターの受け口を差し替え、前の値を返す。計測の範囲を入れ子にしても元へ戻せるようにするため。
    auto* previous=s_skinningWorkTrace;
    s_skinningWorkTrace=counters;
    return previous;
}

namespace {
/// @brief バッチ化したスキニングの Compute シェーダーを ResourceManager ごとに 1 つ持つ持ち主。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
struct SkinningBatchShaderOwner final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> shader; ///< バッチ化スキニングの Compute シェーダー。

    void CreateResources(ResourceManager& resources) override
    {
        shader = resources.Shaders().Load("Assets/Shaders/Pipeline/Skinning/SkinningBatch.cs.hlsl");
    }

    void ReleaseResources(ResourceManager& /*resources*/) override
    {
        // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
        shader = {};
    }
};
} // namespace

ResourceHandle<ShaderTag> ResolveSkinningBatchShader(const RenderViewInputs& ctx)
{
    // バッチ用シェーダーのハンドルを返す。bindless が使えない GPU や、シェーダーが未ロードのときは空のハンドルを返す。
    // 空のときは呼び出し側が単独 Dispatch に切り替える。
    if (!ctx.info.GetCapabilities().bindless) {
        return {};
    }
    const auto shader = ctx.resources.Lifetime().AcquireOwnedSystem<SkinningBatchShaderOwner>().shader;
    return ctx.resources.Get(shader) ? shader : ResourceHandle<ShaderTag>{};
}

namespace {
/// 組分けのキー。「同じ入力頂点・同じ頂点数・同じパレット」の要求は同じ組になり、組ごとに 1 回の Dispatch で複数のメッシュを Y 方向に並べて処理する。
using SkinningGroupKey = std::tuple<uint32_t,uint32_t,uint32_t,uint32_t,uint32_t>;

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

/// @brief 標準経路でバッチ Dispatch するときの共通の入力。
struct ControlBatch {
    const RenderViewInputs& ctx;  ///< 描画の入力。
    RenderPassOutputs& out;  ///< 統計の出力先。
    ResourceHandle<ShaderTag> shader;  ///< バッチ用シェーダー。空なら単独 Dispatch だけを使う。
    ResourceHandle<StructuredBufferTag> palette;  ///< このフレームの骨パレット。
};
using ControlGroup = std::vector<const RenderSkinningInput*>;

/// @brief このフレームの骨行列を、まとめて 1 つの GPU バッファへ転送する。バッチでは全要求が同じパレットを共有し、要求ごとの先頭位置 (boneOffset) で区別する。
ResourceHandle<StructuredBufferTag> UploadControlPalette(const RenderViewInputs& ctx, RenderPassOutputs& out, ResourceHandle<ShaderTag> shader)
{
    if (!shader.IsValid() || ctx.skinningMatrices.empty()) {
        return {};
    }
    auto* trace = s_skinningWorkTrace;
    const auto palette = ctx.resources.Lifetime().AcquireOwnedSystem<SkinningPassPools>().palettePool.Acquire(ctx.resources, ctx.skinningMatrices.size(), sizeof(math::Matrix4));
    if (!palette.IsValid()) {
        return palette;
    }
    const uint64_t bytes = ctx.skinningMatrices.size() * sizeof(math::Matrix4);
    ctx.resources.Update(palette, ctx.skinningMatrices.data(), bytes);
    if (trace) {
        ++trace->bonePaletteUploadCalls;
        trace->bonePaletteUploadBytes += bytes;
    }
    out.statsSkinningPaletteUploadBytes += bytes;
    ++out.statsSkinningPaletteUploads;
    return palette;
}

/// @brief 不正な要求は飛ばし、バッチにできない要求は単独で Dispatch し、できるものは組へ入れる。
void GroupControlRequests(const ControlBatch& batch, std::map<SkinningGroupKey, ControlGroup>& groups)
{
    auto& ctx = batch.ctx;
    for (const auto& input : ctx.skinningRequests) {
        if (!ValidRequest(input, ctx.resources, ctx.skinningMatrices)) {
            continue;
        }
        const auto inputPalette = input.gpuBonePalette ? input.bonePalette : batch.palette;
        if (NeedsSingleDispatch(input, batch.shader, inputPalette)) {
            DispatchOne(input, ctx, batch.out);
            continue;
        }
        groups[MakeSkinningGroupKey(input, inputPalette)].push_back(&input);
    }
}

/// @brief 組の [start, start + count) 件を 1 回の Dispatch で処理する。失敗したら、組の中の要求を 1 件ずつ単独で処理し直す。
void DispatchControlGroup(const ControlBatch& batch, const ControlGroup& group, size_t start, size_t count)
{
    auto& ctx = batch.ctx;
    auto& out = batch.out;
    auto* trace = s_skinningWorkTrace;
    // 行データ (パレットの先頭位置・出力 UAV の番号・骨数) を要求ごとに作る。シェーダーはグループの Y 番号で自分の行を選ぶ。
    std::vector<SkinningRow> rows;
    rows.reserve(count);
    ComputeCall call;
    call.shader = batch.shader;
    call.constantBuffers[cb::SKIN_COMPUTE] = ctx.handles.skinningCB;
    call.srvBuffers[srv::SKIN_SRC_VERTICES] = group[start]->sourceVertices;
    call.srvBuffers[srv::SKIN_BONES] = group[start]->gpuBonePalette ? group[start]->bonePalette : batch.palette;
    for (size_t i = start; i < start + count; ++i) {
        const auto& input = *group[i];
        rows.push_back({input.boneOffset, ctx.resources.Get(input.outputVertices)->GetBindlessUavIndex(), input.boneCount, 0});
        call.indirectWriteVertexBuffers.push_back(input.outputVertices);
    }
    // 行バッファを借りる。借りる前後で作成回数を比べ、増えていなければ使い回せたとして計測に残す。
    const uint64_t rowCreatesBefore=trace?trace->backendRowPoolCreateAttempts:0;
    call.srvBuffers[srv::SKIN_ROWS] = ctx.resources.Lifetime().AcquireOwnedSystem<SkinningPassPools>().rowPool.Acquire(ctx.resources, rows.size(), sizeof(SkinningRow));
    if(trace && call.srvBuffers[srv::SKIN_ROWS].IsValid() && trace->backendRowPoolCreateAttempts==rowCreatesBefore) {
        ++trace->backendRowPoolReuses;
    }
    bool dispatched = false;
    if (call.srvBuffers[srv::SKIN_ROWS].IsValid()) {
        ctx.resources.Update(call.srvBuffers[srv::SKIN_ROWS], rows.data(), rows.size() * sizeof(SkinningRow));
        const uint32_t constants[4] = {group[start]->vertexCount, static_cast<uint32_t>(count), 0, 0};
        ctx.resources.Update(ctx.handles.skinningCB, constants, sizeof(constants));
        // X は頂点を 64 個ずつ、Y は要求の件数。
        call.dispatchX = (group[start]->vertexCount - 1u) / 64u + 1u;
        call.dispatchY = static_cast<uint32_t>(count);
        // メッシュの組ごとに Dispatch を積む。PSO (パイプラインの状態) やディスクリプターの確保に失敗することもあるので、結果を見て代替へ切り替える。
        if (trace) {
            ++trace->backendDispatchAttempts;
        }
        dispatched = ctx.commands.TryDispatch(call, ctx.resources);
    }
    // バッチが失敗したら、組の中の要求を 1 件ずつ単独で処理し直す。
    if (!dispatched) {
        for (size_t i = start; i < start + count; ++i) {
            DispatchOne(*group[i], ctx, out);
        }
        return;
    }
    if (trace) {
        ++trace->backendDispatchSuccesses;
        trace->backendDispatchedVertexCount += static_cast<uint64_t>(count) * group[start]->vertexCount;
    }
    ++out.statsSkinningDispatchCount;
    for (size_t i = start; i < start + count; ++i) {
        out.statsSkinningVertexCount += group[i]->vertexCount;
    }
}
} // namespace

static void ExecuteSkinningRequestsControl(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // スキニング要求を、同じ形のものごとにまとめて Dispatch する標準の経路。フレームの描画準備中に 1 回だけ実行する。
    // 経路は 2 つあり、これは描画スレッド上で直接コマンドを積む方。もう一方は ExecuteSkinningRequests の所有経路。
    // 同じフレームで 2 回走らせない。実行済みの印を先に立てる。
    if (out.skinningExecuted) {
        return;
    }
    out.skinningExecuted = true;
    // 必要なシェーダーと定数バッファが用意できていなければ何もしない (描画側が従来の頂点シェーダーのスキニングへ落ちる)。
    if (!ctx.resources.Get(ctx.handles.skinningComputeCS) || !ctx.resources.Get(ctx.handles.skinningCB)
        || ctx.skinningRequests.empty()) {
        return;
    }
    const auto shader = ResolveSkinningBatchShader(ctx);
    const ControlBatch batch{ctx, out, shader, UploadControlPalette(ctx, out, shader)};
    std::map<SkinningGroupKey, ControlGroup> groups;
    // コンピュートの連続実行を開始する。区間の終わりにまとめて UAV バリア (書き込み完了を待つ印) を入れ、1 回ごとに待たないようにする。
    ctx.commands.BeginComputeBatch();
    GroupControlRequests(batch, groups);
    for (const auto& [key, group] : groups) {
        // D3D12 は Dispatch の Y 方向のグループ数が 65535 までなので、組を 65535 件ずつに分ける。分けても各要求の出力は別々のまま保たれる。
        /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-dispatch
        for (size_t start = 0; start < group.size(); start += 65535u) {
            DispatchControlGroup(batch, group, start, (std::min)(group.size() - start, size_t{65535}));
        }
    }
    // 連続実行を終了し、最後の UAV バリアを入れる。
    ctx.commands.EndComputeBatch();
}
namespace {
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
/// 所有キャッシュの登録表 (最大 16 件) と、それを守る mutex。複数スレッドから同時に取得・解放されうる。
std::mutex s_ownedCacheRegistryMutex;
std::array<std::shared_ptr<OwnedSkinningCache>, 16> s_ownedCacheRegistry;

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

/// @brief 所有経路で 1 回のバッチ処理に必要な入力・資源・結果をまとめた構造体。作業スレッドへ渡すので、値のコピーかハンドルだけを持つ (描画スレッドの文脈への参照は持たない)。
struct OwnedSkinningWork {
    std::vector<RenderSkinningInput> requests;  ///< スキニング要求の列。
    std::vector<math::Matrix4> matrices;  ///< 要求ごとの骨行列。
    ResourceHandle<ShaderTag> computeShader, batchShader;  ///< スキニングのコンピュートシェーダーとバッチ用シェーダー。
    ResourceHandle<ConstantBufferTag> constants;  ///< 定数バッファ。
    std::shared_ptr<OwnedSkinningCache> cache;  ///< 所有するスキニング資源のキャッシュ。
    RenderSkinningBatchReceipt receipt;  ///< 処理結果の受領情報。
    uint64_t vertices = 0, paletteBytes = 0;  ///< 処理した頂点数と骨パレットの転送バイト数。
    uint32_t dispatches = 0, paletteUploads = 0;  ///< Dispatch 回数と骨パレットの転送回数。
    bool traceEnabled = false;  ///< 計測を有効にするか。
    skinning_trace_detail::RequestCounters trace;  ///< 計測カウンター。
};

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
} // namespace

void ExecuteSkinningRequests(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // スキニング要求を実行する入口。環境変数で選ばれた経路 (所有経路か標準経路) を切り替える。
    // フレームの描画準備中に 1 回呼ばれ、結果の統計は ctx へ足される。
    const bool owned = skinning_batch_detail::Enabled();
    // 比較実験のために環境変数が指定された場合だけ、経路の確認ログを 1 回出す。指定が無い通常実行では何も追加しない。
    if (!owned && std::getenv("FBZZ_OWNED_SKINNING_BATCH")) {
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true, std::memory_order_relaxed)) {
            FBZZ_LOG_INFO("OwnedSkinningBatch path=control selected=0 work=0 resourceFrame=%llu", static_cast<unsigned long long>(ctx.resources.Lifetime().FrameStamp()));
        }
    }
    if (!owned) {
        ExecuteSkinningRequestsControl(ctx, out);
        return;
    }
    if (out.skinningExecuted) {
        return;
    }
    out.skinningExecuted = true;
    // 受領票を初期化し、どの ResourceManager・世代・フレームで実行するかを記録する。
    out.skinningBatchReceipt = {};
    out.skinningBatchReceipt.ownedPath = true;
    out.skinningBatchReceipt.resourceInstance = ctx.resources.GetInstanceId();
    out.skinningBatchReceipt.resourceEpoch = ctx.resources.Lifetime().CurrentEpoch();
    out.skinningBatchReceipt.resourceFrame = ctx.resources.Lifetime().FrameStamp();
    if (!ctx.resources.Get(ctx.handles.skinningComputeCS) || !ctx.resources.Get(ctx.handles.skinningCB) || ctx.skinningRequests.empty()) {
        return;
    }
    // 入力と結果は shared_ptr の持ち主が保持し、同期的に終わるまで生かす。GPU 資源やホストへの参照は持たない。
    auto work = std::make_shared<OwnedSkinningWork>();
    work->requests = ctx.skinningRequests;
    work->matrices = ctx.skinningMatrices;
    work->computeShader = ctx.handles.skinningComputeCS;
    work->constants = ctx.handles.skinningCB;
    work->receipt = out.skinningBatchReceipt;
    work->traceEnabled = s_skinningWorkTrace != nullptr;
    // アセットパスの解決などのコールバックは呼び出し元のスレッドで済ませ、作業側には解決済みのハンドルだけを渡す。
    work->batchShader = ResolveSkinningBatchShader(ctx);
    if (work->receipt.resourceInstance != ctx.resources.GetInstanceId() || !work->receipt.resourceEpoch.IsCurrent(ctx.resources)) {
        return;
    }
    work->cache = AcquireOwnedSkinningCache(ctx.commands, ctx.resourceOps, ctx.resources);
    auto& facade = ctx.commands;
    auto& resources = ctx.resources;
    // ホストと窓口は、この同期的な作業の間だけ借りる。文脈・要素・行列の span・計測ポインターは取り込まない。
    ctx.resourceOps.ExecuteResourceOperation([work, &facade, &resources] { RunOwnedSkinningWork(*work, facade, resources); });
    out.skinningBatchReceipt = std::move(work->receipt);
    out.statsSkinningDispatchCount += work->dispatches;
    out.statsSkinningVertexCount += work->vertices;
    out.statsSkinningPaletteUploads += work->paletteUploads;
    out.statsSkinningPaletteUploadBytes += work->paletteBytes;
    if (work->traceEnabled && s_skinningWorkTrace) {
        AddOwnedSkinningCounters(*s_skinningWorkTrace, work->trace);
    }
}

void SkinningComputePass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 描画パスの入口。スキニング要求を実行するだけで、実作業は ExecuteSkinningRequests にある。
    ExecuteSkinningRequests(ctx, out);
}
void ReleaseSkinningRequestCaches(ResourceManager& resources)
{
    // スキニング関連のキャッシュを全部返す。リセット時や終了時に呼ばれ、再生・標準経路・所有経路の 3 つを順に片付ける。
    ReleaseBakedBoneReplayCaches(resources);
    if (auto* pools = resources.Lifetime().TryGetOwnedSystem<SkinningPassPools>()) {
        pools->ReleaseResources(resources);
    }
    ReleaseOwnedSkinningCache(resources);
}
}
