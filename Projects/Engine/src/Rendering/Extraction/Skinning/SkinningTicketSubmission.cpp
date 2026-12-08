/// @file    SkinningTicketSubmission.cpp
/// @brief   準備済みスキニングチケットの提出・再利用と、所有バッチの公開確認。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note SkinningRequestPreparation.cpp (旧 SceneSkinningComputePass.cpp) から、チケットと所有バッチの処理を分けた。振る舞いは変えていない。
/// @note 需要経路の設計は Docs/design/gpu-skinning-demand.md を参照。
#include "SkinningPreparationInternal.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/Geometry/PreparedSkinning.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <vector>

namespace fbzz::scene::skinning_preparation_detail {

/// @note 需要経路の準備済みチケットを提出・再利用し、入力が公開済みの内容と一致する Renderer は準備し直さない。
/// @note 再利用で済んだら DONE を返す。
StageResult ResolveTicketReuse(SkinningPassState& pass, RendererStep& step)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* gpuDemand = pass.gpuDemand;
    auto& bufferReads = pass.bufferReads;
    const EntityID entity = step.entity;
    auto& go = *step.object;
    auto*& smr = step.smr;
    auto*& anim = step.anim;
    auto& bufferStates = step.bufferStates;
    auto& readSceneGeneration = step.readSceneGeneration;
    auto& readComponentLifetime = step.readComponentLifetime;
    auto& useBufferStates = step.useBufferStates;
    auto& currentStates = step.currentStates;
    auto& directSignature = step.directSignature;
    auto& frameStamp = step.frameStamp;
    auto& demandRequired = step.demandRequired;

    // 要求の判定: 出力が今すぐ必要か、省略できる候補かを求め、統計へ数える。
    frameStamp = inputs.frameCount;
    demandRequired = !gpuDemand || gpuDemand->cancelled
        || skinning_demand_detail::NeedsCurrentOutput(inputs.legacyContext, go, *smr, anim);
    if (inputs.statsDemandMode != 0) {
        if (demandRequired) {
            ++inputs.statsDemandRequired;
        }
        else {
            ++inputs.statsDemandCandidates;
        }
    }
    // 省略が取り消された場合: 準備済みのチケットが今のリソースで有効なら、そのまま提出して出力を確定する。
    if ((!gpuDemand || gpuDemand->cancelled) && smr->preparedSkinning) {
        const bool recorded = smr->preparedSkinning->ResourceInstance() == resources.GetInstanceId()
            && smr->preparedSkinning->GetResourceEpoch().IsCurrent(resources)
            && renderer::SubmitPreparedSkinning(smr->preparedSkinning);
        smr->gpuSkinnedThisFrame = recorded;
        smr->gpuSkinningFrame = recorded ? frameStamp : (std::numeric_limits<uint64_t>::max)();
    }
    // 直接照合: 現在の入力が公開済みの内容と同じかを調べる。ボーンベイク再生中は照合しない。
    currentStates = useBufferStates
        ? std::span<const renderer::BufferResourceState>(bufferStates) : std::span<const renderer::BufferResourceState>{};
    directSignature = DirectSignatureResult::UNAVAILABLE;
    if (useBufferStates && (smr->gpuSkinnedThisFrame || (gpuDemand && smr->preparedSkinning)) && !(anim && anim->boneBake.active)) {
        directSignature = CompareSkinningInputs(pass, step, gpuDemand && smr->preparedSkinning != nullptr);
    }
    // 準備済みチケットの再利用: 入力が同じなら再計算せず、公開と統計を更新する。
    // 出力が必要なときは、書き込みの記録状況を確かめて必要ならチケットを提出する。
    const bool canAccessPreparedWrite = gpuDemand && !gpuDemand->cancelled && smr->preparedSkinning
        && bufferReads.HasCurrentReadBoundary();
    const bool sameSkinningInputs = directSignature == DirectSignatureResult::EQUAL_READY
        || directSignature == DirectSignatureResult::EQUAL_UNREADY;
    if (canAccessPreparedWrite && sameSkinningInputs
        && smr->preparedSkinning->ResourceInstance() == resources.GetInstanceId()
        && smr->preparedSkinning->GetResourceEpoch().IsCurrent(resources)) {
        auto ticket = smr->preparedSkinning;
        smr->preparedSkinningFrame = frameStamp;
        uint64_t vertices = 0;
        uint32_t dispatches = 0;
        for (size_t slot = 0; slot < smr->SubmeshCount(); ++slot)
            if (const auto* mesh = smr->SubmeshMesh(slot)) {
                vertices += mesh->cpuSkinnedVertices.size();
                ++dispatches;
            }
        gpuDemand->publications.push_back({entity, readComponentLifetime, readSceneGeneration, smr->model, ticket, vertices, dispatches});
        if (!ticket->Writes().empty() && !ticket->Writes().front().recorded) {
            inputs.statsDemandPrepared += dispatches;
            inputs.statsDemandSkipped += dispatches;
        }
        if (demandRequired) {
            // 元 ticket は旧 snapshot と同じ入力を所有し、可視な別 view でも再準備しない。
            bool recorded = true, needsSubmit = false;
            const auto writes = ticket->Writes();
            for (size_t slot = 0; slot < smr->SubmeshCount(); ++slot) {
                const uint32_t submesh = smr->SubmeshAt(slot);
                const uint32_t row = submesh < smr->preparedSkinningRows.size() ? smr->preparedSkinningRows[submesh] : UINT32_MAX;
                if (row >= writes.size()) {
                    recorded = false;
                    break;
                }
                if (!writes[row].recorded) {
                    needsSubmit = true;
                }
                else {
                    recorded = ticket->IsWriteCurrent(row) && recorded;
                }
            }
            if (recorded && needsSubmit) {
                recorded = gpuDemand->SubmitTicket(ticket);
            }
            smr->gpuSkinnedThisFrame = recorded;
            smr->gpuSkinningFrame = recorded ? frameStamp : (std::numeric_limits<uint64_t>::max)();
        }
        if (smr->gpuSkinnedThisFrame) {
            ReuseCurrentOutput(pass, step, currentStates, frameStamp);
        }
        return StageResult::DONE;
    }
    // チケットを使わない場合: 入力が同じで出力が使える状態なら、現在の出力をそのまま再利用する。
    // どちらにも当てはまらなければ、次の段階で新しく計算する。
    if (directSignature == DirectSignatureResult::EQUAL_READY && bufferReads.HasCurrentReadBoundary()) {
        ReportDirectReuse(pass);
        ReuseCurrentOutput(pass, step, currentStates, frameStamp);
        return StageResult::DONE;
    }
    return StageResult::NEXT;
}

/// @note 準備は元の dispatch 線形化点より前に行う。途中の外部コールバックは全省略を取り消す。
void SubmitDemandCapturedTicket(SkinningPassState& pass)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto& h = inputs.handles;
    auto* gpuDemand = pass.gpuDemand;
    auto& pendingPublications = pass.pendingPublications;
    auto& bakeRequests = pass.bakeRequests;

    // Prepare は元 dispatch 線形化点より前。途中の外部 callback は全省略を取り消す。
    if (gpuDemand && !gpuDemand->cancelled) {
        std::vector<renderer::CapturedSkinningRequest> captured;
        std::vector<math::Matrix4> capturedMatrices;
        std::unordered_map<uint64_t, uint32_t> capturedOffsets;
        for (const auto& publication : pendingPublications)
            if (publication.demandCandidate) for (auto request : publication.capturedRequests) {
                if (static_cast<uint64_t>(request.boneOffset) + request.boneCount > inputs.matrices.size()) {
                    gpuDemand->cancelled = true;
                    break;
                }
                const uint64_t key = (static_cast<uint64_t>(request.boneOffset) << 32) | request.boneCount;
                const auto [offset, inserted] = capturedOffsets.try_emplace(key, static_cast<uint32_t>(capturedMatrices.size()));
                if (inserted) capturedMatrices.insert(capturedMatrices.end(), inputs.matrices.begin() + request.boneOffset,
                    inputs.matrices.begin() + request.boneOffset + request.boneCount);
                request.boneOffset = offset->second;
                captured.push_back(request);
            }
        if (!captured.empty() && !gpuDemand->cancelled) {
            auto ticket = renderer::PrepareCapturedSkinning(inputs.renderer, resources, h.skinningComputeCS, captured, capturedMatrices);
            bool current = ticket && ticket->Writes().size() == captured.size() && !gpuDemand->cancelled;
            for (const auto& publication : pendingPublications) {
                if (!publication.demandCandidate) {
                    continue;
                }
                const auto* component = inputs.scene.GetComponent<SkinnedMeshRenderer>(publication.owner);
                current = current && component && inputs.scene.GetRenderSceneGeneration() == publication.sceneGeneration
                    && inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(publication.owner) == publication.componentLifetime
                    && component->model == publication.model && resources.GetInstanceId() == publication.resourceOwner
                    && publication.resourceEpoch.IsCurrent(resources) && resources.Lifetime().FrameStamp() == publication.resourceFrame;
            }
            if (current) {
                inputs.statsDemandPrepared += captured.size();
                inputs.statsDemandSkipped += captured.size();
                std::vector<bool> deferredRequests(inputs.requests.size(), false);
                uint32_t row = 0;
                for (auto& publication : pendingPublications) {
                    if (!publication.demandCandidate) {
                        continue;
                    }
                    auto* component = inputs.scene.GetComponent<SkinnedMeshRenderer>(publication.owner);
                    component->preparedSkinning = ticket;
                    component->preparedSkinningFrame = publication.frame;
                    component->preparedSkinningRows.assign(component->model->meshes.size(), UINT32_MAX);
                    for (size_t slot = 0; slot < publication.slots.size(); ++slot) {
                        component->preparedSkinningRows[publication.slots[slot].submesh] = row++;
                        deferredRequests[publication.capturedRequestIndices[slot]] = true;
                    }
                    component->gpuSkinnedThisFrame = false;
                    component->gpuSkinningFrame = (std::numeric_limits<uint64_t>::max)();
                    component->gpuSkinningVertexCount = 0;
                    component->gpuSkinningDispatchCount = 0;
                    gpuDemand->publications.push_back({publication.owner, publication.componentLifetime, publication.sceneGeneration,
                        publication.model, ticket, publication.vertices, publication.dispatches});
                    publication.deferred = true;
                }
                size_t destination = 0;
                for (size_t index = 0; index < inputs.requests.size(); ++index) {
                    if (deferredRequests[index]) {
                        continue;
                    }
                    for (auto& bake : bakeRequests)
                        if (bake.requestIndex == index) {
                            bake.requestIndex = static_cast<uint32_t>(destination);
                        }
                    inputs.requests[destination++] = inputs.requests[index];
                }
                inputs.requests.resize(destination);
            }
        }
        gpuDemand->committed = true;
    }
}

/// @note 所有バッチの実行後に、現在の Scene・資源・姿勢・入力が受理時点と一致する Renderer だけを公開する。
void ConfirmOwnedBatchPublications(SkinningPassState& pass)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* trace = pass.trace;
    const bool ownedBatchRequested = pass.ownedBatchRequested;
    auto& pendingPublications = pass.pendingPublications;

    // 戻り値のない Dispatch では成否を判断せず、バックエンドが DIRECT キューの書き込みを公開したときだけ版を進める。
    if (ownedBatchRequested) {
        // 同期パス中もシーンと資源管理者は呼び出し側が所有する。Win32 メッセージによる再入後にコンポーネントを解決し直す。
        for (const auto& publication : pendingPublications) {
            if (publication.sceneGeneration != inputs.scene.GetRenderSceneGeneration() || publication.frame != inputs.frameCount
                || publication.resourceOwner != resources.GetInstanceId() || !publication.resourceEpoch.IsCurrent(resources)
                || publication.resourceFrame != resources.Lifetime().FrameStamp()) {
                continue;
            }
            auto* component = inputs.scene.GetComponent<SkinnedMeshRenderer>(publication.owner);
            // コンポーネントの再解決: 受理時点と同じ Scene・資源・フレームの公開だけを対象にし、同じ所有者のコンポーネントを引き直す。
            auto* object = inputs.scene.GetGameObject(publication.owner);
            if (!component || !object || inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(publication.owner) != publication.componentLifetime) {
                continue;
            }
            // 入れ子のパスが新しいポーズを公開していたら、外側のパスはその公開状態を失効させない。
            if (component->gpuSkinningContent != publication.content) {
                continue;
            }
            // 受理時点との照合 (1/4): 有効状態・モデル・サブメッシュ数が受理時点と同じかを確かめる。
            bool current = component->enabled && object->activeInHierarchy() && component->model == publication.model
                && component->model && component->model->meshes.size() == publication.modelMeshCount
                && component->SubmeshCount() == publication.slotCount;
            // 受理時点との照合 (2/4): 祖先の Animator と、その姿勢の行列が受理時点とバイト単位で同じかを確かめる。
            AnimatorComponent* animator = nullptr;
            EntityID animatorOwner = EntityID::INVALID;
            for (auto* ancestor = object; ancestor; ancestor = ancestor->GetParent())
                if ((animator = ancestor->GetComponent<AnimatorComponent>())) {
                    animatorOwner = ancestor->GetID();
                    break;
                }
            current &= animatorOwner == publication.animator
                && (!animator || inputs.scene.GetComponentLifetime<AnimatorComponent>(animatorOwner) == publication.animatorLifetime);
            const auto* currentPose = animator && !animator->boneMatrices.empty() ? &animator->boneMatrices
                : component->model && component->model->skeleton && !component->model->skeleton->referencePose.empty()
                    ? &component->model->skeleton->referencePose : nullptr;
            current &= currentPose && currentPose->size() == publication.pose.size();
            if (current) {
                current = std::memcmp(currentPose->data(), publication.pose.data(), publication.pose.size() * sizeof(math::Matrix4)) == 0;
            }
            if (animator) {
                const auto& bake = animator->boneBake;
                // 受理時点との照合 (3/4): ボーンベイクの再生状態 (クリップ・フレーム・補間重み) が受理時点と同じかを確かめる。
                const auto& witness = publication.bake;
                const bool bakedSignature = bake.active && bake.source != nullptr;
                current &= bakedSignature == witness.active;
                if (bakedSignature) current &= animator->boneBakeMode == witness.mode && bake.generation == witness.generation
                    && bake.source == witness.source && bake.target == witness.target
                    && bake.frame.first == witness.first && bake.frame.second == witness.second && std::bit_cast<uint32_t>(bake.frame.alpha) == witness.alpha
                    && bake.targetFrame.first == witness.targetFirst && bake.targetFrame.second == witness.targetSecond
                    && std::bit_cast<uint32_t>(bake.targetFrame.alpha) == witness.targetAlpha && std::bit_cast<uint32_t>(bake.blendWeight) == witness.blend;
            }
            // 受理時点との照合 (4/4): 実行側の受領記録と、各サブメッシュの入力・出力バッファの状態が一致するかを確かめる。
            // 1 つでも違えば公開せず、公開状態を失効させる。
            const auto& receipt = inputs.batchReceipt;
            current &= receipt.ownedPath && receipt.resourceInstance == publication.resourceOwner && receipt.resourceEpoch == publication.resourceEpoch
                && receipt.resourceFrame == publication.resourceFrame;
            for (const auto& slot : publication.slots) {
                if (!current) {
                    break;
                }
                const auto* mesh = component->SubmeshMesh(slot.slot);
                renderer::BufferResourceMetadata metadata;
                // 受理した CPU メタデータは変化の手掛かりに限り、GPU 書き込みの成功は実行側の受領記録で確認する。
                current = component->SubmeshAt(slot.slot) == slot.submesh && mesh == slot.mesh && mesh
                    && mesh->cpuSkinnedVertices.size() == slot.vertices
                    && component->ResolveSlotVertexBuffer(slot.slot, mesh->vertexBuffer) == slot.source
                    && slot.submesh < component->skinnedVertexBuffers.size() && component->skinnedVertexBuffers[slot.submesh] == slot.output
                    && resources.Buffers().GetMetadata(slot.source, metadata) && metadata.contentVersion == slot.acceptedSourceVersion
                    && slot.acceptedSourceVersion != 0 && slot.requestIndex < receipt.writes.size();
                if (current) {
                    const auto& write = receipt.writes[slot.requestIndex];
                    renderer::BufferResourceMetadata outputMetadata;
                    current = write.output == slot.output && write.recorded && write.resultingVersion > write.previousVersion
                        && resources.Buffers().GetMetadata(slot.output, outputMetadata) && outputMetadata.gpuWritable
                        && outputMetadata.stride == sizeof(renderer::Vertex) && outputMetadata.sizeBytes / sizeof(renderer::Vertex) >= slot.vertices;
                }
            }
            if (!current) {
                InvalidatePublication(*component);
            }
            else {
                component->gpuSkinnedThisFrame = true;
                component->gpuSkinningFrame = publication.frame;
                component->gpuSkinningVertexCount = publication.vertices;
                component->gpuSkinningDispatchCount = publication.dispatches;
                if (trace) {
                    ++trace->nativePublishedRenderers;
                }
            }
        }
    }
}

} // namespace fbzz::scene::skinning_preparation_detail
