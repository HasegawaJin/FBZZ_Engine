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

/// @note 現在の姿勢のパレットを用意し、submesh ごとに入力・出力バッファを確保してスキニング要求を追加する。
/// @note 要求を追加できた場合は、内容シグネチャを Renderer へ公開し、GPU 実行後の確認用に公開待ちの記録を残す。
void BuildSkinningRequests(SkinningPassState& pass, RendererStep& step)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* trace = pass.trace;
    auto& skinCpu = pass.skinCpu;
    auto* gpuDemand = pass.gpuDemand;
    auto& bufferReads = pass.bufferReads;
    const bool ownedBatchRequested = pass.ownedBatchRequested;
    const bool packed = pass.packed;
    auto& packedOffsets = pass.packedOffsets;
    auto& pendingPublications = pass.pendingPublications;
    auto& bakeRequests = pass.bakeRequests;
    auto& go = *step.object;
    auto*& smr = step.smr;
    auto*& anim = step.anim;
    auto& animatorEntity = step.animatorEntity;
    auto*& matrices = step.matrices;
    auto& meshCount = step.meshCount;
    auto& useBufferStates = step.useBufferStates;
    auto& frameStamp = step.frameStamp;
    auto& demandRequired = step.demandRequired;
    auto& content = *step.content;

    // ボーン行列の確保: packed なら共有行列配列へ追記し、そうでなければ Entity ごとのパレットバッファを取得する。
    // 不正なパレットなら公開を無効にして、この Renderer の要求を作らない。
    renderer::ResourceHandle<renderer::StructuredBufferTag> bonePalette;
    uint32_t boneOffset = 0;
    const EntityID paletteEntity = anim ? animatorEntity : go.GetID();
    if (packed) {
        if (matrices->size() > UINT32_MAX || inputs.matrices.size() > UINT32_MAX - matrices->size()) {
            InvalidatePublication(*smr);
            return;
        }
        const auto [it, inserted] = packedOffsets.try_emplace(paletteEntity,
            static_cast<uint32_t>(inputs.matrices.size()));
        boneOffset = it->second;
        if (inserted) {
            inputs.matrices.insert(inputs.matrices.end(), matrices->begin(), matrices->end());
        }
    } else {
        const bool needsUpload = !skinning_cache_detail::HasSkinningPalette(resources, paletteEntity);
        bonePalette = skinning_cache_detail::AcquireBonePalette(resources, paletteEntity, *matrices, trace);
        const auto* palette = resources.Get(bonePalette);
        if (!palette || palette->GetStride() != sizeof(math::Matrix4) || palette->GetElementCount() == 0
            || palette->GetSize() / sizeof(math::Matrix4) < palette->GetElementCount()) {
            InvalidatePublication(*smr);
            return;
        }
        if (needsUpload) {
            ++inputs.statsPaletteUploads;
            inputs.statsPaletteUploadBytes += matrices->size() * sizeof(math::Matrix4);
        }
    }

    // 公開記録の準備: 所有者・世代・フレームなど、結果を書き戻すときの照合用情報を記録する。
    // 旧 ticket の出力へは書かないよう、準備済みスキニングの状態を捨てる。
    bool allSkinned = smr->SubmeshCount() != 0;
    PendingPublication publication;
    publication.owner = go.GetID();
    publication.componentLifetime = inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(publication.owner);
    publication.sceneGeneration = inputs.scene.GetRenderSceneGeneration();
    publication.resourceOwner = resources.GetInstanceId();
    publication.resourceEpoch = resources.Lifetime().CurrentEpoch();
    publication.resourceFrame = resources.Lifetime().FrameStamp();
    publication.frame = frameStamp;
    publication.model = smr->model;
    publication.demandCandidate = gpuDemand && !gpuDemand->cancelled && !ownedBatchRequested && packed
        && !demandRequired;
    // 次の dirty 姿勢は旧 ticket 出力へ書かない。旧 snapshot がその lease を引き続き保持する。
    smr->preparedSkinning.reset();
    smr->preparedSkinningRows.clear();
    smr->preparedSkinningFrame = (std::numeric_limits<uint64_t>::max)();
    if (ownedBatchRequested) {
        publication.modelMeshCount = meshCount;
        publication.slotCount = smr->SubmeshCount();
        publication.animator = animatorEntity;
        publication.animatorLifetime = anim ? inputs.scene.GetComponentLifetime<AnimatorComponent>(animatorEntity) : 0;
        publication.pose = *matrices;
        publication.content.assign(content.begin(), content.end());
        if (anim) {
            const auto& bake = anim->boneBake;
            publication.bake = {anim->boneBakeMode, bake.active && bake.source != nullptr, bake.generation, bake.source, bake.target,
                bake.frame.first, bake.frame.second, std::bit_cast<uint32_t>(bake.frame.alpha),
                bake.targetFrame.first, bake.targetFrame.second, std::bit_cast<uint32_t>(bake.targetFrame.alpha),
                std::bit_cast<uint32_t>(bake.blendWeight)};
        }
    }
    // サブメッシュごとの要求: この Renderer が描く submesh だけを対象に、入力頂点バッファと出力バッファを用意する。
    // 出力が用意できないサブメッシュがあれば、全体のスキニング済みフラグを下ろす。
    uint64_t skinnedVertexCount = 0;
    uint32_t skinningDispatchCount = 0;
    // この Renderer が実際に描く submesh だけをスキニングする。ノードごとに子 GameObject
    // へ分けた構成では同じモデルを参照する Renderer が複数並ぶため、全員がモデル全体を
    // 変形すると子の数だけ同じ計算を繰り返し、負荷が submesh 数倍になる。
    const size_t slotCount = smr->SubmeshCount();
    for (size_t slot = 0; slot < slotCount; ++slot) {
        const uint32_t submeshIndex = smr->SubmeshAt(slot);
        if (submeshIndex == UINT32_MAX || submeshIndex >= meshCount) {
            allSkinned = false;
            continue;
        }
        // 以降の mi は model->meshes / 各バッファ配列と同じ添字。
        const size_t mi = static_cast<size_t>(submeshIndex);
        const auto& meshPtr = smr->model->meshes[mi];
        if (!meshPtr) {
            allSkinned = false;
            continue;
        }
        // 入力頂点: ソースの頂点バッファを確認し、形式や要素数が合わなければこのサブメッシュを飛ばす。
        const auto source = smr->ResolveSlotVertexBuffer(slot, meshPtr->vertexBuffer);
        uint64_t capturedSourceVersion = 0;
        const auto srcVertices = skinning_cache_detail::EnsureSourceVertexBuffer(resources, *meshPtr, source, matrices->size(), trace,
            useBufferStates ? &bufferReads : nullptr, publication.demandCandidate ? &capturedSourceVersion : nullptr);
        const uint32_t vertexCount = static_cast<uint32_t>(meshPtr->cpuSkinnedVertices.size());
        const auto* sourceVertices = resources.Get(srcVertices);
        if (vertexCount == 0 || !sourceVertices || sourceVertices->GetStride() != sizeof(renderer::SkinnedVertex)
            || sourceVertices->GetElementCount() < vertexCount
            || sourceVertices->GetSize() / sizeof(renderer::SkinnedVertex) < vertexCount) {
            allSkinned = false;
            continue;
        }

        // ポーズが異なるため出力は renderer 別に所有し、現在の頂点数を収める容量だけを再利用する。
        auto& outBuffer = smr->skinnedVertexBuffers[mi];
        const size_t outputBytes = static_cast<size_t>(vertexCount) * sizeof(renderer::Vertex);
        const auto* output = useBufferStates ? bufferReads.Get(outBuffer) : resources.Get(outBuffer.Get());
        // 同じ model/source handle の topology growth でも旧容量へ書かない。解放は ResourceManager の GPU fence へ委ねる。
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
        if (!outBuffer.IsValid()) {
            if(trace) {
                ++trace->outputCreateAttempts;
            }
            outBuffer = resources.Buffers().CreateGpuWritableVertex(
                outputBytes,
                static_cast<uint32_t>(sizeof(renderer::Vertex)));
            // バックエンド未対応ならここで無効ハンドルが返る。VS 経路へ落とす。
            if (!outBuffer.IsValid()) {
                allSkinned = false;
                break;
            }
            if(trace) {
                ++trace->outputCreateSuccesses;
            }
        }
        output = useBufferStates ? bufferReads.Get(outBuffer) : resources.Get(outBuffer.Get());
        if (!output || output->GetStride() != sizeof(renderer::Vertex)
            || output->GetSize() / sizeof(renderer::Vertex) < vertexCount
            || output->GetBindlessUavIndex() == renderer::INVALID_BINDLESS_INDEX) {
            allSkinned = false;
            continue;
        }

        if (ownedBatchRequested) {
            renderer::BufferResourceMetadata metadata;
            const bool live = resources.Buffers().GetMetadata(source, metadata);
            publication.slots.push_back({slot, mi, meshPtr.get(), source, outBuffer, vertexCount,
                live ? metadata.contentVersion : 0, inputs.requests.size()});
        }
        inputs.requests.push_back({srcVertices, bonePalette, outBuffer, vertexCount, boneOffset,
            packed ? static_cast<uint32_t>(matrices->size()) : 0u});
        if (publication.demandCandidate) {
            publication.capturedRequestIndices.push_back(inputs.requests.size() - 1u);
            publication.capturedRequests.push_back({source, {}, capturedSourceVersion, vertexCount,
                boneOffset, static_cast<uint32_t>(matrices->size())});
            publication.slots.push_back({slot, mi, meshPtr.get(), source, outBuffer, vertexCount, 0, 0});
        }
        if (trace) {
            ++trace->requestedDispatches;
            trace->requestedVertexCount += vertexCount;
        }
        if (packed && anim && anim->boneBake.active && anim->boneBakeMode >= static_cast<int>(BoneBakeMode::GPU_SHARED)) {
            bakeRequests.push_back({static_cast<uint32_t>(inputs.requests.size() - 1u), &anim->boneBake, smr->model, animatorEntity, inputs.scene.GetComponentLifetime<AnimatorComponent>(animatorEntity)});
            if(trace) {
                ++trace->boneBakeQueuedReplayRows;
            }
        }
        publication.outputs.emplace_back(outBuffer, output->GetContentVersion());

        skinnedVertexCount += vertexCount;
        ++skinningDispatchCount;
    }

    // 要求の確定: 計測を更新し、すべてのサブメッシュを変形できたかを記録して公開の準備を進める。
    if(trace && skinningDispatchCount!=0) {
        ++trace->renderersWithOutputRequests;
    }
    // GPU 書き込みと現在の所有者の一致を確認してから、所有済みの作業結果を公開する。
    smr->gpuSkinnedThisFrame = !ownedBatchRequested && allSkinned;
    // 全サブメッシュを変形できたときだけ、今回の内容シグネチャを保持する。
    // 次フレームの再利用判定で、この内容と入力を照合する。
    if(allSkinned){
        if(!trace) {
            smr->gpuSkinningContent.assign(content.begin(),content.end());
        }
        else{
            const size_t capacityBefore=smr->gpuSkinningContent.capacity();
            const uint64_t start=skinCpu.Mark();
            smr->gpuSkinningContent.assign(content.begin(),content.end());
            trace->signatureAssignNs+=skinCpu.Elapsed(start);
            ++trace->signatureAssignCalls;
            ++trace->signatureClockPairCount;
            trace->signatureAssignCopyLogicalBytes+=content.size()*sizeof(uint32_t);
            if(smr->gpuSkinningContent.capacity()!=capacityBefore){
                ++trace->signatureDestinationPayloadAllocationCalls;
                trace->signatureDestinationPayloadAllocationBytes+=smr->gpuSkinningContent.capacity()*sizeof(uint32_t);
            }
        }
    }else{
        const uint64_t start=trace?skinCpu.Mark():0;
        smr->gpuSkinningContent.clear();
        if(trace){
            trace->signatureClearNs+=skinCpu.Elapsed(start);
            ++trace->signatureClearCalls;
            ++trace->signatureClockPairCount;
        }
    }
    if (ownedBatchRequested || publication.demandCandidate) {
        publication.vertices = skinnedVertexCount;
        publication.dispatches = skinningDispatchCount;
    }
    if (allSkinned) {
        pendingPublications.push_back(std::move(publication));
    }
    smr->gpuSkinningFrame = ownedBatchRequested ? (std::numeric_limits<uint64_t>::max)() : frameStamp;
    smr->gpuSkinningVertexCount = ownedBatchRequested ? 0 : skinnedVertexCount;
    smr->gpuSkinningDispatchCount = ownedBatchRequested ? 0 : skinningDispatchCount;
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
