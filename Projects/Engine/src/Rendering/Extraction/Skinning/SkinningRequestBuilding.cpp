/// @file    SkinningRequestBuilding.cpp
/// @brief   スキニング要求と出力バッファの構築、およびコンポーネントへの公開状態の確定。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note SkinningRequestPreparation.cpp (旧 SceneSkinningComputePass.cpp) から、要求の構築と公開を分けた。振る舞いは変えていない。
#include "SkinningPreparationInternal.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <bit>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace fbzz::scene::skinning_preparation_detail {

namespace {

/// @note CS のスレッドグループ幅。SkinningCompute.cs.hlsl の SKINNING_GROUP_SIZE と一致させること。
constexpr uint32_t kSkinningGroupSize = 64u;

/// @note StructuredBuffer は定数バッファのように整列しないため、HLSL の頂点レイアウトとサイズを合わせる。
static_assert(sizeof(renderer::SkinnedVertex) == 76,
    "SkinSrcVertex in SkinningCompute.cs.hlsl must match renderer::SkinnedVertex (76 bytes)");
static_assert(sizeof(renderer::Vertex) == 60,
    "SkinnedOutVertex in SkinningCompute.cs.hlsl must match renderer::Vertex (60 bytes)");

/// @note SkinningConstants (b0) — CS 側と一致させること。
struct SkinningCB {
    uint32_t vertexCount = 0;
    uint32_t _pad0 = 0;
    uint32_t _pad1 = 0;
    uint32_t _pad2 = 0;
};
}

/// @note 公開済みの GPU スキニング状態と、準備済みチケットの参照を捨てる。古い姿勢を現在の変形として使わせないために使う。
void InvalidatePublication(SkinnedMeshRenderer& smr)
{
    smr.gpuSkinnedThisFrame = false;
    smr.gpuSkinningFrame = (std::numeric_limits<uint64_t>::max)();
    smr.gpuSkinningVertexCount = 0;
    smr.gpuSkinningDispatchCount = 0;
    smr.gpuSkinningContent.clear();
    smr.preparedSkinning.reset();
    smr.preparedSkinningRows.clear();
    smr.preparedSkinningFrame = (std::numeric_limits<uint64_t>::max)();
}

namespace {

/// @brief 1 つの Renderer のスキニング要求を作る間だけ持ち回る、パレット・公開待ちの記録・累計。
struct RequestBuild {
    renderer::ResourceHandle<renderer::StructuredBufferTag> bonePalette; ///< Entity ごとのパレット (packed なら無効)。
    uint32_t boneOffset = 0;           ///< packed のとき、共有行列配列内の先頭添字。
    bool allSkinned = false;           ///< すべての submesh を変形できたか。
    PendingPublication publication;    ///< GPU 実行後の公開確認用の記録。
    uint64_t skinnedVertexCount = 0;   ///< 要求した頂点の合計数。
    uint32_t skinningDispatchCount = 0; ///< 要求した dispatch の数。
};

/// @brief 1 つの submesh について、要求を追加するために揃った入力と出力。
struct SlotRequest {
    size_t slot = 0;                   ///< SkinnedMeshRenderer のローカルスロット番号。
    size_t submesh = 0;                ///< model->meshes と各バッファ配列を引く添字。
    const renderer::Mesh* mesh = nullptr; ///< 対象のメッシュ。
    renderer::ResourceHandle<renderer::BufferTag> source;                       ///< 元の頂点バッファ。
    renderer::ResourceHandle<renderer::StructuredBufferTag> sourceVertices;      ///< スキニング入力の StructuredBuffer。
    uint64_t capturedSourceVersion = 0; ///< 入力頂点バッファの内容の版 (需要経路の捕捉用)。
    uint32_t vertexCount = 0;          ///< 頂点数。
    uint64_t outputVersion = 0;        ///< 出力バッファの要求前の内容の版。
};

/// @brief 1 つの submesh の処理結果。
enum class SlotResult { SKIPPED, ABORT, REQUESTED };

/// @brief ボーン行列の確保: packed なら共有行列配列へ追記し、そうでなければ Entity ごとのパレットバッファを取得する。
/// @return 不正なパレットなら公開を無効にして false を返し、この Renderer の要求は作らない。
bool PrepareBonePalette(SkinningPassState& pass, RendererStep& step, RequestBuild& build)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    const auto* matrices = step.matrices;
    const EntityID paletteEntity = step.anim ? step.animatorEntity : step.object->GetID();
    if (pass.packed) {
        if (matrices->size() > UINT32_MAX || inputs.matrices.size() > UINT32_MAX - matrices->size()) {
            InvalidatePublication(*step.smr);
            return false;
        }
        const auto [it, inserted] = pass.packedOffsets.try_emplace(paletteEntity,
            static_cast<uint32_t>(inputs.matrices.size()));
        build.boneOffset = it->second;
        if (inserted) {
            inputs.matrices.insert(inputs.matrices.end(), matrices->begin(), matrices->end());
        }
        return true;
    }
    const bool needsUpload = !skinning_cache_detail::HasSkinningPalette(resources, paletteEntity);
    build.bonePalette = skinning_cache_detail::AcquireBonePalette(resources, paletteEntity, *matrices, pass.trace);
    const auto* palette = resources.Get(build.bonePalette);
    if (!palette || palette->GetStride() != sizeof(math::Matrix4) || palette->GetElementCount() == 0
        || palette->GetSize() / sizeof(math::Matrix4) < palette->GetElementCount()) {
        InvalidatePublication(*step.smr);
        return false;
    }
    if (needsUpload) {
        ++inputs.statsPaletteUploads;
        inputs.statsPaletteUploadBytes += matrices->size() * sizeof(math::Matrix4);
    }
    return true;
}

/// @brief 所有バッチの公開確認用に、ボーンベイクの受理時点の状態を記録する。
void RecordOwnedBakeWitness(const AnimatorComponent& anim, PendingPublication& publication)
{
    const auto& bake = anim.boneBake;
    publication.bake = {anim.boneBakeMode, bake.active && bake.source != nullptr, bake.generation, bake.source, bake.target,
        bake.frame.first, bake.frame.second, std::bit_cast<uint32_t>(bake.frame.alpha),
        bake.targetFrame.first, bake.targetFrame.second, std::bit_cast<uint32_t>(bake.targetFrame.alpha),
        std::bit_cast<uint32_t>(bake.blendWeight)};
}

/// @brief 公開記録の準備: 所有者・世代・フレームなど、結果を書き戻すときの照合用情報を記録する。
/// @note 旧 ticket の出力へは書かないよう、準備済みスキニングの状態を捨てる。
void BeginPublication(SkinningPassState& pass, RendererStep& step, RequestBuild& build)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* smr = step.smr;
    build.allSkinned = smr->SubmeshCount() != 0;
    auto& publication = build.publication;
    publication.owner = step.object->GetID();
    publication.componentLifetime = inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(publication.owner);
    publication.sceneGeneration = inputs.scene.GetRenderSceneGeneration();
    publication.resourceOwner = resources.GetInstanceId();
    publication.resourceEpoch = resources.Lifetime().CurrentEpoch();
    publication.resourceFrame = resources.Lifetime().FrameStamp();
    publication.frame = step.frameStamp;
    publication.model = smr->model;
    publication.demandCandidate = pass.gpuDemand && !pass.gpuDemand->cancelled && !pass.ownedBatchRequested && pass.packed
        && !step.demandRequired;
    // 次の dirty 姿勢は旧 ticket 出力へ書かない。旧 snapshot がその lease を引き続き保持する。
    smr->preparedSkinning.reset();
    smr->preparedSkinningRows.clear();
    smr->preparedSkinningFrame = (std::numeric_limits<uint64_t>::max)();
    if (!pass.ownedBatchRequested) {
        return;
    }
    publication.modelMeshCount = step.meshCount;
    publication.slotCount = smr->SubmeshCount();
    publication.animator = step.animatorEntity;
    publication.animatorLifetime = step.anim ? inputs.scene.GetComponentLifetime<AnimatorComponent>(step.animatorEntity) : 0;
    publication.pose = *step.matrices;
    publication.content.assign(step.content->begin(), step.content->end());
    if (step.anim) {
        RecordOwnedBakeWitness(*step.anim, publication);
    }
}

/// @brief 出力バッファが使えない状態 (形式・容量・UAV 不足) なら解放して空にし、使えるならそのまま残す。
/// @note 同じ model/source handle の topology growth でも旧容量へ書かない。解放は ResourceManager の GPU fence へ委ねる。
void ReleaseUnusableOutput(SkinningPassState& pass, RendererStep& step, renderer::ResourceManager& resources,
    SkinnedMeshRenderer& smr, size_t submesh, size_t outputBytes)
{
    auto* trace = pass.trace;
    auto& outBuffer = smr.skinnedVertexBuffers[submesh];
    const auto* output = step.useBufferStates ? pass.bufferReads.Get(outBuffer) : resources.Get(outBuffer.Get());
    if (output && (output->GetStride() != sizeof(renderer::Vertex) || output->GetSize() < outputBytes
        || output->GetBindlessUavIndex() == renderer::INVALID_BINDLESS_INDEX)) {
        if (trace) {
            ++trace->outputReleaseCalls;
            if (output->GetSize() < outputBytes) {
                ++trace->outputCapacityRejects;
            }
        }
        resources.Release(outBuffer.Get());
        outBuffer = {};
    } else if (!output) outBuffer = {};
}

/// @brief ポーズが異なるため出力は renderer 別に所有し、現在の頂点数を収める容量だけを再利用する。
/// @return 出力が用意できれば REQUESTED、この submesh を飛ばすなら SKIPPED、バックエンド未対応で作れなければ ABORT。
SlotResult EnsureOutputBuffer(SkinningPassState& pass, RendererStep& step, SkinnedMeshRenderer& smr, SlotRequest& request)
{
    auto& resources = pass.inputs.resources;
    auto* trace = pass.trace;
    auto& outBuffer = smr.skinnedVertexBuffers[request.submesh];
    const size_t outputBytes = static_cast<size_t>(request.vertexCount) * sizeof(renderer::Vertex);
    ReleaseUnusableOutput(pass, step, resources, smr, request.submesh, outputBytes);
    if (!outBuffer.IsValid()) {
        if(trace) {
            ++trace->outputCreateAttempts;
        }
        outBuffer = resources.Buffers().CreateGpuWritableVertex(
            outputBytes,
            static_cast<uint32_t>(sizeof(renderer::Vertex)));
        // バックエンド未対応ならここで無効ハンドルが返る。VS 経路へ落とす。
        if (!outBuffer.IsValid()) {
            return SlotResult::ABORT;
        }
        if(trace) {
            ++trace->outputCreateSuccesses;
        }
    }
    const auto* output = step.useBufferStates ? pass.bufferReads.Get(outBuffer) : resources.Get(outBuffer.Get());
    if (!output || output->GetStride() != sizeof(renderer::Vertex)
        || output->GetSize() / sizeof(renderer::Vertex) < request.vertexCount
        || output->GetBindlessUavIndex() == renderer::INVALID_BINDLESS_INDEX) {
        return SlotResult::SKIPPED;
    }
    request.outputVersion = output->GetContentVersion();
    return SlotResult::REQUESTED;
}

/// @brief 用意できた submesh のスキニング要求を追加し、公開待ちの記録・捕捉・ベイク再生の要求・計測を更新する。
void AppendSlotRequest(SkinningPassState& pass, RendererStep& step, RequestBuild& build, const SlotRequest& request)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* trace = pass.trace;
    auto* smr = step.smr;
    auto* anim = step.anim;
    auto& publication = build.publication;
    const auto& outBuffer = smr->skinnedVertexBuffers[request.submesh];
    const uint32_t vertexCount = request.vertexCount;
    if (pass.ownedBatchRequested) {
        renderer::BufferResourceMetadata metadata;
        const bool live = resources.Buffers().GetMetadata(request.source, metadata);
        publication.slots.push_back({request.slot, request.submesh, request.mesh, request.source, outBuffer, vertexCount,
            live ? metadata.contentVersion : 0, inputs.requests.size()});
    }
    inputs.requests.push_back({request.sourceVertices, build.bonePalette, outBuffer, vertexCount, build.boneOffset,
        pass.packed ? static_cast<uint32_t>(step.matrices->size()) : 0u});
    if (publication.demandCandidate) {
        publication.capturedRequestIndices.push_back(inputs.requests.size() - 1u);
        publication.capturedRequests.push_back({request.source, {}, request.capturedSourceVersion, vertexCount,
            build.boneOffset, static_cast<uint32_t>(step.matrices->size())});
        publication.slots.push_back({request.slot, request.submesh, request.mesh, request.source, outBuffer, vertexCount, 0, 0});
    }
    if (trace) {
        ++trace->requestedDispatches;
        trace->requestedVertexCount += vertexCount;
    }
    if (pass.packed && anim && anim->boneBake.active && anim->boneBakeMode >= static_cast<int>(BoneBakeMode::GPU_SHARED)) {
        pass.bakeRequests.push_back({static_cast<uint32_t>(inputs.requests.size() - 1u), &anim->boneBake, smr->model, step.animatorEntity, inputs.scene.GetComponentLifetime<AnimatorComponent>(step.animatorEntity)});
        if(trace) {
            ++trace->boneBakeQueuedReplayRows;
        }
    }
    publication.outputs.emplace_back(outBuffer, request.outputVersion);

    build.skinnedVertexCount += vertexCount;
    ++build.skinningDispatchCount;
}

/// @brief submesh 1 つの入力頂点と出力バッファを用意し、用意できれば要求を追加する。
/// @note 用意できない submesh があれば全体のスキニング済みフラグを下ろす。
SlotResult BuildSlotRequest(SkinningPassState& pass, RendererStep& step, RequestBuild& build, size_t slot)
{
    auto& resources = pass.inputs.resources;
    auto* smr = step.smr;
    const uint32_t submeshIndex = smr->SubmeshAt(slot);
    if (submeshIndex == UINT32_MAX || submeshIndex >= step.meshCount) {
        build.allSkinned = false;
        return SlotResult::SKIPPED;
    }
    // 以降の mi は model->meshes / 各バッファ配列と同じ添字。
    const size_t mi = static_cast<size_t>(submeshIndex);
    const auto& meshPtr = smr->model->meshes[mi];
    if (!meshPtr) {
        build.allSkinned = false;
        return SlotResult::SKIPPED;
    }
    // 入力頂点: ソースの頂点バッファを確認し、形式や要素数が合わなければこのサブメッシュを飛ばす。
    SlotRequest request;
    request.slot = slot;
    request.submesh = mi;
    request.mesh = meshPtr.get();
    request.source = smr->ResolveSlotVertexBuffer(slot, meshPtr->vertexBuffer);
    request.sourceVertices = skinning_cache_detail::EnsureSourceVertexBuffer(resources, *meshPtr, request.source, step.matrices->size(),
        {pass.trace, step.useBufferStates ? &pass.bufferReads : nullptr,
            build.publication.demandCandidate ? &request.capturedSourceVersion : nullptr});
    request.vertexCount = static_cast<uint32_t>(meshPtr->cpuSkinnedVertices.size());
    const auto* sourceVertices = resources.Get(request.sourceVertices);
    if (request.vertexCount == 0 || !sourceVertices || sourceVertices->GetStride() != sizeof(renderer::SkinnedVertex)
        || sourceVertices->GetElementCount() < request.vertexCount
        || sourceVertices->GetSize() / sizeof(renderer::SkinnedVertex) < request.vertexCount) {
        build.allSkinned = false;
        return SlotResult::SKIPPED;
    }
    const SlotResult output = EnsureOutputBuffer(pass, step, *smr, request);
    if (output != SlotResult::REQUESTED) {
        build.allSkinned = false;
        return output;
    }
    AppendSlotRequest(pass, step, build, request);
    return SlotResult::REQUESTED;
}

/// @brief 全サブメッシュを変形できたときだけ今回の内容シグネチャを保持し、できなければ消す。計測が有効ならその時間も記録する。
/// @note 次フレームの再利用判定で、この内容と入力を照合する。
void StoreSkinningContent(SkinningPassState& pass, RendererStep& step, bool allSkinned)
{
    auto* trace = pass.trace;
    auto& skinCpu = pass.skinCpu;
    auto* smr = step.smr;
    const auto& content = *step.content;
    if (!allSkinned) {
        const uint64_t start = trace ? skinCpu.Mark() : 0;
        smr->gpuSkinningContent.clear();
        if (trace) {
            trace->signatureClearNs += skinCpu.Elapsed(start);
            ++trace->signatureClearCalls;
            ++trace->signatureClockPairCount;
        }
        return;
    }
    if (!trace) {
        smr->gpuSkinningContent.assign(content.begin(), content.end());
        return;
    }
    const size_t capacityBefore = smr->gpuSkinningContent.capacity();
    const uint64_t start = skinCpu.Mark();
    smr->gpuSkinningContent.assign(content.begin(), content.end());
    trace->signatureAssignNs += skinCpu.Elapsed(start);
    ++trace->signatureAssignCalls;
    ++trace->signatureClockPairCount;
    trace->signatureAssignCopyLogicalBytes += content.size() * sizeof(uint32_t);
    if (smr->gpuSkinningContent.capacity() != capacityBefore) {
        ++trace->signatureDestinationPayloadAllocationCalls;
        trace->signatureDestinationPayloadAllocationBytes += smr->gpuSkinningContent.capacity() * sizeof(uint32_t);
    }
}

/// @brief 要求の確定: 計測を更新し、すべてのサブメッシュを変形できたかを記録して公開の準備を進める。
void FinishSkinningRequests(SkinningPassState& pass, RendererStep& step, RequestBuild& build)
{
    auto* trace = pass.trace;
    auto* smr = step.smr;
    const bool ownedBatchRequested = pass.ownedBatchRequested;
    if(trace && build.skinningDispatchCount!=0) {
        ++trace->renderersWithOutputRequests;
    }
    // GPU 書き込みと現在の所有者の一致を確認してから、所有済みの作業結果を公開する。
    smr->gpuSkinnedThisFrame = !ownedBatchRequested && build.allSkinned;
    StoreSkinningContent(pass, step, build.allSkinned);
    auto& publication = build.publication;
    if (ownedBatchRequested || publication.demandCandidate) {
        publication.vertices = build.skinnedVertexCount;
        publication.dispatches = build.skinningDispatchCount;
    }
    if (build.allSkinned) {
        pass.pendingPublications.push_back(std::move(publication));
    }
    smr->gpuSkinningFrame = ownedBatchRequested ? (std::numeric_limits<uint64_t>::max)() : step.frameStamp;
    smr->gpuSkinningVertexCount = ownedBatchRequested ? 0 : build.skinnedVertexCount;
    smr->gpuSkinningDispatchCount = ownedBatchRequested ? 0 : build.skinningDispatchCount;
}

}

/// @note 現在の姿勢のパレットを用意し、submesh ごとに入力・出力バッファを確保してスキニング要求を追加する。
/// @note 要求を追加できた場合は、内容シグネチャを Renderer へ公開し、GPU 実行後の確認用に公開待ちの記録を残す。
void BuildSkinningRequests(SkinningPassState& pass, RendererStep& step)
{
    RequestBuild build;
    if (!PrepareBonePalette(pass, step, build)) {
        return;
    }
    BeginPublication(pass, step, build);
    // この Renderer が実際に描く submesh だけをスキニングする。ノードごとに子 GameObject
    // へ分けた構成では同じモデルを参照する Renderer が複数並ぶため、全員がモデル全体を
    // 変形すると子の数だけ同じ計算を繰り返し、負荷が submesh 数倍になる。
    const size_t slotCount = step.smr->SubmeshCount();
    for (size_t slot = 0; slot < slotCount; ++slot) {
        if (BuildSlotRequest(pass, step, build, slot) == SlotResult::ABORT) {
            break;
        }
    }
    FinishSkinningRequests(pass, step, build);
}

/// @note 所有バッチを使わない経路で、出力の内容版が進んだ Renderer だけを公開状態のまま残し、そうでなければ失効させる。
void PublishComputedOutputs(SkinningPassState& pass)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* trace = pass.trace;
    const bool ownedBatchRequested = pass.ownedBatchRequested;
    auto& pendingPublications = pass.pendingPublications;

    for (const auto& publication : pendingPublications) {
        if (ownedBatchRequested) {
            continue;
        }
        if (publication.deferred) {
            continue;
        }
        bool allWritten = true;
        for (const auto& [handle, previousVersion] : publication.outputs) {
            const auto* output = resources.Get(handle);
            if (!output || output->GetContentVersion() <= previousVersion) {
                allWritten = false;
                break;
            }
        }
        // 他のアクターの準備中の編集がバッファ待機で実行され得るため、以前のコンポーネントのアドレスを使わない。
        auto* component = inputs.scene.GetComponent<SkinnedMeshRenderer>(publication.owner);
        if (!component || inputs.scene.GetRenderSceneGeneration() != publication.sceneGeneration
            || inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(publication.owner) != publication.componentLifetime
            || component->model != publication.model) {
            continue;
        }
        allWritten &= publication.resourceOwner == resources.GetInstanceId() && publication.resourceEpoch.IsCurrent(resources)
            && publication.resourceFrame == resources.Lifetime().FrameStamp() && publication.frame == inputs.frameCount;
        if (!allWritten) {
            InvalidatePublication(*component);
        }
        if(trace && component->gpuSkinnedThisFrame) {
            ++trace->nativePublishedRenderers;
        }
    }
}

} // namespace fbzz::scene::skinning_preparation_detail
