/// @file    SkinningComputePass.cpp
/// @brief   スキニングをコンピュートシェーダーで実行する標準経路 (組分けと Dispatch) と、経路の切り替えの入口。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "SkinningComputeInternal.hpp"
#include <Graphics/Features/Geometry/Animation/SkinningComputePass.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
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

namespace skinning_detail {

/// 計測用のカウンターへのポインター。スレッドごとに持ち、計測を有効にしたスレッドだけが値を持つ。
thread_local skinning_trace_detail::RequestCounters* s_skinningWorkTrace=nullptr;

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

} // namespace skinning_detail

using skinning_detail::MakeSkinningGroupKey;
using skinning_detail::NeedsSingleDispatch;
using skinning_detail::OwnedSkinningWork;
using skinning_detail::SkinningGroupKey;
using skinning_detail::SkinningRow;
using skinning_detail::SkinningRowBufferFactory;
using skinning_detail::ValidRequest;
using skinning_detail::s_skinningWorkTrace;
using skinning_detail::AcquireOwnedSkinningCache;
using skinning_detail::AddOwnedSkinningCounters;
using skinning_detail::ReleaseOwnedSkinningCache;
using skinning_detail::RunOwnedSkinningWork;

namespace {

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

void DispatchOne(const RenderSkinningInput& input, const SkinningComputePass::Inputs& in, RenderPassOutputs& out)
{
    // 要求 1 件を、バッチ化せずに単独で Dispatch (コンピュートシェーダーの実行) する。
    // まとめて処理できない要求 (パレットが無い・頂点が多すぎるなど) や、バッチの Dispatch が失敗したときの代替として使う。
    auto* trace=s_skinningWorkTrace;
    // 骨行列が CPU 側にある場合は、プールから GPU バッファを借りて行列を書き込む。GPU 上のパレットを使う場合は何もしない。
    auto palette = input.bonePalette;
    if (input.boneCount && !input.gpuBonePalette) {
        palette = in.core.Resources().Lifetime().AcquireOwnedSystem<SkinningPassPools>().palettePool.Acquire(in.core.Resources(), input.boneCount, sizeof(math::Matrix4));
        if (!palette.IsValid()) {
            return;
        }
        in.core.Resources().Update(palette, in.passInputs.skinningMatrices.data() + input.boneOffset,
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
    in.core.Resources().Update(in.skinning.skinningCB, constants, sizeof(constants));
    // コンピュート呼び出しの内容を組み立てる。入力頂点と骨パレットは SRV (読み取り専用)、出力頂点は UAV (書き込み可能) として渡す。
    ComputeCall call;
    call.shader = in.skinning.skinningComputeCS;
    call.constantBuffers[cb::SKIN_COMPUTE] = in.skinning.skinningCB;
    call.srvBuffers[srv::SKIN_SRC_VERTICES] = input.sourceVertices;
    call.srvBuffers[srv::SKIN_BONES] = palette;
    call.uavVertexBuffer = input.outputVertices;
    // シェーダーは 1 グループ 64 スレッドなので、頂点数を 64 で切り上げた数のグループを起動する。
    call.dispatchX = (input.vertexCount - 1u) / 64u + 1u;
    if (trace) {
        ++trace->backendDispatchAttempts;
    }
    // コマンドリストへ Dispatch を積む。成功したときだけ統計を増やす。
    if (in.core.Commands().TryDispatch(call, in.core.Resources())) {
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

ResourceHandle<ShaderTag> ResolveSkinningBatchShader(const IRendererInfo& info, ResourceManager& resources)
{
    // バッチ用シェーダーのハンドルを返す。bindless が使えない GPU や、シェーダーが未ロードのときは空のハンドルを返す。
    // 空のときは呼び出し側が単独 Dispatch に切り替える。
    if (!info.GetCapabilities().bindless) {
        return {};
    }
    const auto shader = resources.Lifetime().AcquireOwnedSystem<SkinningBatchShaderOwner>().shader;
    return resources.Get(shader) ? shader : ResourceHandle<ShaderTag>{};
}

namespace {
/// @brief 標準経路でバッチ Dispatch するときの共通の入力。
struct ControlBatch {
    const SkinningComputePass::Inputs& in;  ///< パスが読む部品 (記録の窓口・要求の列・スキニング用の資源)。
    RenderPassOutputs& out;  ///< 統計の出力先。
    ResourceHandle<ShaderTag> shader;  ///< バッチ用シェーダー。空なら単独 Dispatch だけを使う。
    ResourceHandle<StructuredBufferTag> palette;  ///< このフレームの骨パレット。
};
using ControlGroup = std::vector<const RenderSkinningInput*>;

/// @brief このフレームの骨行列を、まとめて 1 つの GPU バッファへ転送する。バッチでは全要求が同じパレットを共有し、要求ごとの先頭位置 (boneOffset) で区別する。
ResourceHandle<StructuredBufferTag> UploadControlPalette(const SkinningComputePass::Inputs& in, RenderPassOutputs& out, ResourceHandle<ShaderTag> shader)
{
    if (!shader.IsValid() || in.passInputs.skinningMatrices.empty()) {
        return {};
    }
    auto* trace = s_skinningWorkTrace;
    const auto palette = in.core.Resources().Lifetime().AcquireOwnedSystem<SkinningPassPools>().palettePool.Acquire(in.core.Resources(), in.passInputs.skinningMatrices.size(), sizeof(math::Matrix4));
    if (!palette.IsValid()) {
        return palette;
    }
    const uint64_t bytes = in.passInputs.skinningMatrices.size() * sizeof(math::Matrix4);
    in.core.Resources().Update(palette, in.passInputs.skinningMatrices.data(), bytes);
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
    auto& in = batch.in;
    for (const auto& input : in.passInputs.skinningRequests) {
        if (!ValidRequest(input, in.core.Resources(), in.passInputs.skinningMatrices)) {
            continue;
        }
        const auto inputPalette = input.gpuBonePalette ? input.bonePalette : batch.palette;
        if (NeedsSingleDispatch(input, batch.shader, inputPalette)) {
            DispatchOne(input, in, batch.out);
            continue;
        }
        groups[MakeSkinningGroupKey(input, inputPalette)].push_back(&input);
    }
}

/// @brief 組の [start, start + count) 件を 1 回の Dispatch で処理する。失敗したら、組の中の要求を 1 件ずつ単独で処理し直す。
void DispatchControlGroup(const ControlBatch& batch, const ControlGroup& group, size_t start, size_t count)
{
    auto& in = batch.in;
    auto& out = batch.out;
    auto* trace = s_skinningWorkTrace;
    // 行データ (パレットの先頭位置・出力 UAV の番号・骨数) を要求ごとに作る。シェーダーはグループの Y 番号で自分の行を選ぶ。
    std::vector<SkinningRow> rows;
    rows.reserve(count);
    ComputeCall call;
    call.shader = batch.shader;
    call.constantBuffers[cb::SKIN_COMPUTE] = in.skinning.skinningCB;
    call.srvBuffers[srv::SKIN_SRC_VERTICES] = group[start]->sourceVertices;
    call.srvBuffers[srv::SKIN_BONES] = group[start]->gpuBonePalette ? group[start]->bonePalette : batch.palette;
    for (size_t i = start; i < start + count; ++i) {
        const auto& input = *group[i];
        rows.push_back({input.boneOffset, in.core.Resources().Get(input.outputVertices)->GetBindlessUavIndex(), input.boneCount, 0});
        call.indirectWriteVertexBuffers.push_back(input.outputVertices);
    }
    // 行バッファを借りる。借りる前後で作成回数を比べ、増えていなければ使い回せたとして計測に残す。
    const uint64_t rowCreatesBefore=trace?trace->backendRowPoolCreateAttempts:0;
    call.srvBuffers[srv::SKIN_ROWS] = in.core.Resources().Lifetime().AcquireOwnedSystem<SkinningPassPools>().rowPool.Acquire(in.core.Resources(), rows.size(), sizeof(SkinningRow));
    if(trace && call.srvBuffers[srv::SKIN_ROWS].IsValid() && trace->backendRowPoolCreateAttempts==rowCreatesBefore) {
        ++trace->backendRowPoolReuses;
    }
    bool dispatched = false;
    if (call.srvBuffers[srv::SKIN_ROWS].IsValid()) {
        in.core.Resources().Update(call.srvBuffers[srv::SKIN_ROWS], rows.data(), rows.size() * sizeof(SkinningRow));
        const uint32_t constants[4] = {group[start]->vertexCount, static_cast<uint32_t>(count), 0, 0};
        in.core.Resources().Update(in.skinning.skinningCB, constants, sizeof(constants));
        // X は頂点を 64 個ずつ、Y は要求の件数。
        call.dispatchX = (group[start]->vertexCount - 1u) / 64u + 1u;
        call.dispatchY = static_cast<uint32_t>(count);
        // メッシュの組ごとに Dispatch を積む。PSO (パイプラインの状態) やディスクリプターの確保に失敗することもあるので、結果を見て代替へ切り替える。
        if (trace) {
            ++trace->backendDispatchAttempts;
        }
        dispatched = in.core.Commands().TryDispatch(call, in.core.Resources());
    }
    // バッチが失敗したら、組の中の要求を 1 件ずつ単独で処理し直す。
    if (!dispatched) {
        for (size_t i = start; i < start + count; ++i) {
            DispatchOne(*group[i], in, out);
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

static void ExecuteSkinningRequestsControl(const SkinningComputePass::Inputs& in, RenderPassOutputs& out)
{
    // スキニング要求を、同じ形のものごとにまとめて Dispatch する標準の経路。フレームの描画準備中に 1 回だけ実行する。
    // 経路は 2 つあり、これは描画スレッド上で直接コマンドを積む方。もう一方は ExecuteSkinningRequests の所有経路。
    // 同じフレームで 2 回走らせない。実行済みの印を先に立てる。
    if (out.skinningExecuted) {
        return;
    }
    out.skinningExecuted = true;
    // 必要なシェーダーと定数バッファが用意できていなければ何もしない (描画側が従来の頂点シェーダーのスキニングへ落ちる)。
    if (!in.core.Resources().Get(in.skinning.skinningComputeCS) || !in.core.Resources().Get(in.skinning.skinningCB)
        || in.passInputs.skinningRequests.empty()) {
        return;
    }
    const auto shader = ResolveSkinningBatchShader(in.core.Info(), in.core.Resources());
    const ControlBatch batch{in, out, shader, UploadControlPalette(in, out, shader)};
    std::map<SkinningGroupKey, ControlGroup> groups;
    // コンピュートの連続実行を開始する。区間の終わりにまとめて UAV バリア (書き込み完了を待つ印) を入れ、1 回ごとに待たないようにする。
    in.core.Commands().BeginComputeBatch();
    GroupControlRequests(batch, groups);
    for (const auto& [key, group] : groups) {
        // D3D12 は Dispatch の Y 方向のグループ数が 65535 までなので、組を 65535 件ずつに分ける。分けても各要求の出力は別々のまま保たれる。
        /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-dispatch
        for (size_t start = 0; start < group.size(); start += 65535u) {
            DispatchControlGroup(batch, group, start, (std::min)(group.size() - start, size_t{65535}));
        }
    }
    // 連続実行を終了し、最後の UAV バリアを入れる。
    in.core.Commands().EndComputeBatch();
}

static void RunSkinningRequests(const SkinningComputePass::Inputs& in, RenderPassOutputs& out)
{
    // スキニング要求を実行する本体。環境変数で選ばれた経路 (所有経路か標準経路) を切り替える。
    // フレームの描画準備中に 1 回呼ばれ、結果の統計は out へ足される。
    const bool owned = skinning_batch_detail::Enabled();
    // 比較実験のために環境変数が指定された場合だけ、経路の確認ログを 1 回出す。指定が無い通常実行では何も追加しない。
    if (!owned && std::getenv("FBZZ_OWNED_SKINNING_BATCH")) {
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true, std::memory_order_relaxed)) {
            FBZZ_LOG_INFO("OwnedSkinningBatch path=control selected=0 work=0 resourceFrame=%llu", static_cast<unsigned long long>(in.core.Resources().Lifetime().FrameStamp()));
        }
    }
    if (!owned) {
        ExecuteSkinningRequestsControl(in, out);
        return;
    }
    if (out.skinningExecuted) {
        return;
    }
    out.skinningExecuted = true;
    // 受領票を初期化し、どの ResourceManager・世代・フレームで実行するかを記録する。
    out.skinningBatchReceipt = {};
    out.skinningBatchReceipt.ownedPath = true;
    out.skinningBatchReceipt.resourceInstance = in.core.Resources().GetInstanceId();
    out.skinningBatchReceipt.resourceEpoch = in.core.Resources().Lifetime().CurrentEpoch();
    out.skinningBatchReceipt.resourceFrame = in.core.Resources().Lifetime().FrameStamp();
    if (!in.core.Resources().Get(in.skinning.skinningComputeCS) || !in.core.Resources().Get(in.skinning.skinningCB) || in.passInputs.skinningRequests.empty()) {
        return;
    }
    // 入力と結果は shared_ptr の持ち主が保持し、同期的に終わるまで生かす。GPU 資源やホストへの参照は持たない。
    auto work = std::make_shared<OwnedSkinningWork>();
    work->requests = in.passInputs.skinningRequests;
    work->matrices = in.passInputs.skinningMatrices;
    work->computeShader = in.skinning.skinningComputeCS;
    work->constants = in.skinning.skinningCB;
    work->receipt = out.skinningBatchReceipt;
    work->traceEnabled = s_skinningWorkTrace != nullptr;
    // アセットパスの解決などのコールバックは呼び出し元のスレッドで済ませ、作業側には解決済みのハンドルだけを渡す。
    work->batchShader = ResolveSkinningBatchShader(in.core.Info(), in.core.Resources());
    if (work->receipt.resourceInstance != in.core.Resources().GetInstanceId() || !work->receipt.resourceEpoch.IsCurrent(in.core.Resources())) {
        return;
    }
    work->cache = AcquireOwnedSkinningCache(in.core.Commands(), in.core.ResourceOps(), in.core.Resources());
    auto& facade = in.core.Commands();
    auto& resources = in.core.Resources();
    // ホストと窓口は、この同期的な作業の間だけ借りる。文脈・要素・行列の span・計測ポインターは取り込まない。
    in.core.ResourceOps().ExecuteResourceOperation([work, &facade, &resources] { RunOwnedSkinningWork(*work, facade, resources); });
    out.skinningBatchReceipt = std::move(work->receipt);
    out.statsSkinningDispatchCount += work->dispatches;
    out.statsSkinningVertexCount += work->vertices;
    out.statsSkinningPaletteUploads += work->paletteUploads;
    out.statsSkinningPaletteUploadBytes += work->paletteBytes;
    if (work->traceEnabled && s_skinningWorkTrace) {
        AddOwnedSkinningCounters(*s_skinningWorkTrace, work->trace);
    }
}

void ExecuteSkinningRequests(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // グラフの外 (フレームの描画準備中) からスキニング要求を実行する入口。パスと同じ部品を ctx から取り出して実行する。
    // 結果の統計は out へ足される。
    const ViewCore core{ctx};
    pass_part_detail::NoSnapshot none;
    const auto in = MakeParts<SkinningComputePass::Inputs>(ctx, core, none);
    RunSkinningRequests(in, out);
}

void SkinningComputePass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 描画パスの入口。スキニング要求を実行するだけで、実作業は RunSkinningRequests にある。
    RunSkinningRequests(in, out);
}

FBZZ_DEFINE_PASS_WITH(SkinningComputePass, FBZZ_GRAPHICS_API);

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
