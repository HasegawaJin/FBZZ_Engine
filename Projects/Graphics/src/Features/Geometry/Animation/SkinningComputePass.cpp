/// @file    SkinningComputePass.cpp
/// @brief   スキニング要求をコンピュートシェーダーで実行するパスの入口。要求を所有する作業へ写し、描画スレッドのバッチ実行へ渡す。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include "SkinningComputeInternal.hpp"
#include <Graphics/Features/Geometry/Animation/BakedBoneReplay.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputePass.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/SkinningTrace.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <memory>
#include <utility>

namespace fbzz::renderer {

namespace skinning_detail {

/// 計測用のカウンターへのポインター。スレッドごとに持ち、計測を有効にしたスレッドだけが値を持つ。
thread_local skinning_trace_detail::RequestCounters* s_skinningWorkTrace=nullptr;

} // namespace skinning_detail

using skinning_detail::AcquireSkinningBatchCache;
using skinning_detail::AddSkinningCounters;
using skinning_detail::ReleaseSkinningBatchCache;
using skinning_detail::RunSkinningBatch;
using skinning_detail::SkinningBatchWork;
using skinning_detail::s_skinningWorkTrace;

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

static void RunSkinningRequests(const SkinningComputePass::Inputs& in, RenderPassOutputs& out)
{
    // スキニング要求を実行する本体。入力を 1 つの作業 (SkinningBatchWork) へ写し、描画スレッドでまとめて Dispatch する。
    // フレームの描画準備中に 1 回呼ばれ、結果の統計は out へ足される。
    // 同じフレームで 2 回走らせない。実行済みの印を先に立てる。
    if (out.skinningExecuted) {
        return;
    }
    out.skinningExecuted = true;
    // 受領票を初期化し、どの ResourceManager の世代・フレームで実行するかを記録する。
    out.skinningBatchReceipt = {};
    out.skinningBatchReceipt.resourceEpoch = in.core.Resources().Lifetime().CurrentEpoch();
    out.skinningBatchReceipt.resourceFrame = in.core.Resources().Lifetime().FrameStamp();
    // 必要なシェーダーと定数バッファが用意できていなければ何もしない (描画側が頂点シェーダーのスキニングへ落ちる)。
    if (!in.core.Resources().Get(in.skinning.skinningComputeCS) || !in.core.Resources().Get(in.skinning.skinningCB) || in.passInputs.skinningRequests.empty()) {
        return;
    }
    // 入力と結果は shared_ptr の持ち主が保持し、同期的に終わるまで生かす。GPU 資源やホストへの参照は持たない。
    auto work = std::make_shared<SkinningBatchWork>();
    work->requests = in.passInputs.skinningRequests;
    work->matrices = in.passInputs.skinningMatrices;
    work->computeShader = in.skinning.skinningComputeCS;
    work->constants = in.skinning.skinningCB;
    work->receipt = out.skinningBatchReceipt;
    work->traceEnabled = s_skinningWorkTrace != nullptr;
    // アセットパスの解決などのコールバックは呼び出し元のスレッドで済ませ、作業側には解決済みのハンドルだけを渡す。
    work->batchShader = ResolveSkinningBatchShader(in.core.Info(), in.core.Resources());
    if (!work->receipt.resourceEpoch.IsCurrent(in.core.Resources())) {
        return;
    }
    work->cache = AcquireSkinningBatchCache(in.core.Commands(), in.core.ResourceOps(), in.core.Resources());
    auto& facade = in.core.Commands();
    auto& resources = in.core.Resources();
    // ホストと窓口は、この同期的な作業の間だけ借りる。文脈・要素・行列の span・計測ポインターは取り込まない。
    in.core.ResourceOps().ExecuteResourceOperation([work, &facade, &resources] { RunSkinningBatch(*work, facade, resources); });
    out.skinningBatchReceipt = std::move(work->receipt);
    out.stats.skinningDispatchCount += work->dispatches;
    out.stats.skinningVertexCount += work->vertices;
    out.stats.skinningPaletteUploads += work->paletteUploads;
    out.stats.skinningPaletteUploadBytes += work->paletteBytes;
    if (work->traceEnabled && s_skinningWorkTrace) {
        AddSkinningCounters(*s_skinningWorkTrace, work->trace);
    }
}

void ExecuteSkinningRequests(const ViewCore& core, RenderPassOutputs& out)
{
    // グラフの外 (フレームの描画準備中) からスキニング要求を実行する入口。パスと同じ部品 (Inputs) を共通部分から作って実行する。
    // 結果の統計は out へ足される。
    const SkinningComputePass::Inputs in{core, core.PassInputs(), core.Owner<SkinningComputeResources>()};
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
    // スキニング関連のキャッシュを全部返す。リセット時や終了時に呼ばれ、ボーンベイクの再生用とバッチ用を順に片付ける。
    ReleaseBakedBoneReplayCaches(resources);
    ReleaseSkinningBatchCache(resources);
}
}
