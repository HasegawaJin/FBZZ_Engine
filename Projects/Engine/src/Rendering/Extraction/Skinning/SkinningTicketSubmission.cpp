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

namespace {

/// @brief 要求の判定: 出力が今すぐ必要か、省略できる候補かを求め、統計へ数える。
void DetermineDemandRequired(SkinningPassState& pass, RendererStep& step)
{
    auto& inputs = pass.inputs;
    auto* gpuDemand = pass.gpuDemand;
    step.frameStamp = inputs.frameCount;
    step.demandRequired = !gpuDemand || gpuDemand->cancelled
        || skinning_demand_detail::NeedsCurrentOutput(inputs.legacyContext, *step.object, *step.smr, step.anim);
    if (inputs.statsDemandMode != 0) {
        if (step.demandRequired) {
            ++inputs.statsDemandRequired;
        }
        else {
            ++inputs.statsDemandCandidates;
        }
    }
}

/// @brief 省略が取り消された場合: 準備済みのチケットが今のリソースで有効なら、そのまま提出して出力を確定する。
void SubmitPreparedTicketIfCancelled(SkinningPassState& pass, RendererStep& step)
{
    auto& resources = pass.inputs.resources;
    auto* smr = step.smr;
    if (!((!pass.gpuDemand || pass.gpuDemand->cancelled) && smr->preparedSkinning)) {
        return;
    }
    const bool recorded = smr->preparedSkinning->ResourceInstance() == resources.GetInstanceId()
        && smr->preparedSkinning->GetResourceEpoch().IsCurrent(resources)
        && renderer::SubmitPreparedSkinning(smr->preparedSkinning);
    smr->gpuSkinnedThisFrame = recorded;
    smr->gpuSkinningFrame = recorded ? step.frameStamp : (std::numeric_limits<uint64_t>::max)();
}

/// @brief 直接照合: 現在の入力が公開済みの内容と同じかを調べる。ボーンベイク再生中は照合しない。
void ClassifyDirectSignature(SkinningPassState& pass, RendererStep& step)
{
    auto* gpuDemand = pass.gpuDemand;
    const auto* smr = step.smr;
    step.currentStates = step.useBufferStates
        ? std::span<const renderer::BufferResourceState>(step.bufferStates) : std::span<const renderer::BufferResourceState>{};
    step.directSignature = DirectSignatureResult::UNAVAILABLE;
    if (step.useBufferStates && (smr->gpuSkinnedThisFrame || (gpuDemand && smr->preparedSkinning))
        && !(step.anim && step.anim->boneBake.active)) {
        step.directSignature = CompareSkinningInputs(pass, step, gpuDemand && smr->preparedSkinning != nullptr);
    }
}

/// @brief 出力が必要なときの再提出: 元 ticket の書き込みの記録状況を確かめ、必要なら提出して公開状態を更新する。
/// @note 元 ticket は旧 snapshot と同じ入力を所有し、可視な別 view でも再準備しない。
void ResubmitRequiredTicket(SkinningPassState& pass, RendererStep& step, const std::shared_ptr<renderer::PreparedSkinningTicket>& ticket)
{
    auto* smr = step.smr;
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
        recorded = pass.gpuDemand->SubmitTicket(ticket);
    }
    smr->gpuSkinnedThisFrame = recorded;
    smr->gpuSkinningFrame = recorded ? step.frameStamp : (std::numeric_limits<uint64_t>::max)();
}

/// @brief 準備済みチケットの再利用: 入力が同じなら再計算せず、公開と統計を更新する。
/// @return 再利用して準備を終えたら true。
bool TryReusePreparedTicket(SkinningPassState& pass, RendererStep& step)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* gpuDemand = pass.gpuDemand;
    auto* smr = step.smr;
    const bool canAccessPreparedWrite = gpuDemand && !gpuDemand->cancelled && smr->preparedSkinning
        && pass.bufferReads.HasCurrentReadBoundary();
    const bool sameSkinningInputs = step.directSignature == DirectSignatureResult::EQUAL_READY
        || step.directSignature == DirectSignatureResult::EQUAL_UNREADY;
    if (!(canAccessPreparedWrite && sameSkinningInputs
        && smr->preparedSkinning->ResourceInstance() == resources.GetInstanceId()
        && smr->preparedSkinning->GetResourceEpoch().IsCurrent(resources))) {
        return false;
    }
    auto ticket = smr->preparedSkinning;
    smr->preparedSkinningFrame = step.frameStamp;
    uint64_t vertices = 0;
    uint32_t dispatches = 0;
    for (size_t slot = 0; slot < smr->SubmeshCount(); ++slot)
        if (const auto* mesh = smr->SubmeshMesh(slot)) {
            vertices += mesh->cpuSkinnedVertices.size();
            ++dispatches;
        }
    gpuDemand->publications.push_back({step.entity, step.readComponentLifetime, step.readSceneGeneration, smr->model, ticket, vertices, dispatches});
    if (!ticket->Writes().empty() && !ticket->Writes().front().recorded) {
        inputs.statsDemandPrepared += dispatches;
        inputs.statsDemandSkipped += dispatches;
    }
    if (step.demandRequired) {
        ResubmitRequiredTicket(pass, step, ticket);
    }
    if (smr->gpuSkinnedThisFrame) {
        ReuseCurrentOutput(pass, step, step.currentStates, step.frameStamp);
    }
    return true;
}

}

/// @note 需要経路の準備済みチケットを提出・再利用し、入力が公開済みの内容と一致する Renderer は準備し直さない。
/// @note 再利用で済んだら DONE を返す。
StageResult ResolveTicketReuse(SkinningPassState& pass, RendererStep& step)
{
    DetermineDemandRequired(pass, step);
    SubmitPreparedTicketIfCancelled(pass, step);
    ClassifyDirectSignature(pass, step);
    // 準備済みチケットの再利用: 入力が同じなら再計算せず、公開と統計を更新する。
    // 出力が必要なときは、書き込みの記録状況を確かめて必要ならチケットを提出する。
    if (TryReusePreparedTicket(pass, step)) {
        return StageResult::DONE;
    }
    // チケットを使わない場合: 入力が同じで出力が使える状態なら、現在の出力をそのまま再利用する。
    // どちらにも当てはまらなければ、次の段階で新しく計算する。
    if (step.directSignature == DirectSignatureResult::EQUAL_READY && pass.bufferReads.HasCurrentReadBoundary()) {
        ReportDirectReuse(pass);
        ReuseCurrentOutput(pass, step, step.currentStates, step.frameStamp);
        return StageResult::DONE;
    }
    return StageResult::NEXT;
}

namespace {

/// @brief 省略候補の要求を、ボーン行列を重複排除しながら捕捉する。行列の範囲が不正なら省略全体を取り消す。
void CaptureDemandRequests(SkinningPassState& pass, std::vector<renderer::CapturedSkinningRequest>& captured,
    std::vector<math::Matrix4>& capturedMatrices)
{
    auto& inputs = pass.inputs;
    std::unordered_map<uint64_t, uint32_t> capturedOffsets;
    for (const auto& publication : pass.pendingPublications)
        if (publication.demandCandidate) for (auto request : publication.capturedRequests) {
            if (static_cast<uint64_t>(request.boneOffset) + request.boneCount > inputs.matrices.size()) {
                pass.gpuDemand->cancelled = true;
                break;
            }
            const uint64_t key = (static_cast<uint64_t>(request.boneOffset) << 32) | request.boneCount;
            const auto [offset, inserted] = capturedOffsets.try_emplace(key, static_cast<uint32_t>(capturedMatrices.size()));
            if (inserted) capturedMatrices.insert(capturedMatrices.end(), inputs.matrices.begin() + request.boneOffset,
                inputs.matrices.begin() + request.boneOffset + request.boneCount);
            request.boneOffset = offset->second;
            captured.push_back(request);
        }
}

/// @brief 準備したチケットが、現在の Scene・資源・各 Renderer と受理時点で一致するか。
bool IsCapturedTicketCurrent(SkinningPassState& pass, const std::shared_ptr<renderer::PreparedSkinningTicket>& ticket, size_t capturedCount)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    bool current = ticket && ticket->Writes().size() == capturedCount && !pass.gpuDemand->cancelled;
    for (const auto& publication : pass.pendingPublications) {
        if (!publication.demandCandidate) {
            continue;
        }
        const auto* component = inputs.scene.GetComponent<SkinnedMeshRenderer>(publication.owner);
        current = current && component && inputs.scene.GetRenderSceneGeneration() == publication.sceneGeneration
            && inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(publication.owner) == publication.componentLifetime
            && component->model == publication.model && resources.GetInstanceId() == publication.resourceOwner
            && publication.resourceEpoch.IsCurrent(resources) && resources.Lifetime().FrameStamp() == publication.resourceFrame;
    }
    return current;
}

/// @brief 省略候補の Renderer へチケットを割り当て、公開記録を需要状態へ移す。
/// @return 元の要求列から取り除く要求を示す印。
std::vector<bool> AttachTicketToCandidates(SkinningPassState& pass, const std::shared_ptr<renderer::PreparedSkinningTicket>& ticket)
{
    auto& inputs = pass.inputs;
    std::vector<bool> deferredRequests(inputs.requests.size(), false);
    uint32_t row = 0;
    for (auto& publication : pass.pendingPublications) {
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
        pass.gpuDemand->publications.push_back({publication.owner, publication.componentLifetime, publication.sceneGeneration,
            publication.model, ticket, publication.vertices, publication.dispatches});
        publication.deferred = true;
    }
    return deferredRequests;
}

/// @brief 印のついた要求を要求列から取り除いて詰め、ボーンベイク再生の要求の添字を付け替える。
void RemoveDeferredRequests(SkinningPassState& pass, const std::vector<bool>& deferredRequests)
{
    auto& inputs = pass.inputs;
    size_t destination = 0;
    for (size_t index = 0; index < inputs.requests.size(); ++index) {
        if (deferredRequests[index]) {
            continue;
        }
        for (auto& bake : pass.bakeRequests)
            if (bake.requestIndex == index) {
                bake.requestIndex = static_cast<uint32_t>(destination);
            }
        inputs.requests[destination++] = inputs.requests[index];
    }
    inputs.requests.resize(destination);
}

}

/// @note 準備は元の dispatch 線形化点より前に行う。途中の外部コールバックは全省略を取り消す。
void SubmitDemandCapturedTicket(SkinningPassState& pass)
{
    auto& inputs = pass.inputs;
    auto* gpuDemand = pass.gpuDemand;

    // Prepare は元 dispatch 線形化点より前。途中の外部 callback は全省略を取り消す。
    if (!gpuDemand) {
        return;
    }
    if (!gpuDemand->cancelled) {
        std::vector<renderer::CapturedSkinningRequest> captured;
        std::vector<math::Matrix4> capturedMatrices;
        CaptureDemandRequests(pass, captured, capturedMatrices);
        if (!captured.empty() && !gpuDemand->cancelled) {
            auto ticket = renderer::PrepareCapturedSkinning(inputs.renderer, inputs.resources, inputs.skinning.skinningComputeCS, captured, capturedMatrices);
            if (IsCapturedTicketCurrent(pass, ticket, captured.size())) {
                inputs.statsDemandPrepared += captured.size();
                inputs.statsDemandSkipped += captured.size();
                RemoveDeferredRequests(pass, AttachTicketToCandidates(pass, ticket));
            }
        }
        gpuDemand->committed = true;
    }
}

namespace {

/// @brief 祖先から最も近い Animator を探す。見つからなければ null で、owner は INVALID のまま。
AnimatorComponent* FindAncestorAnimator(GameObject& object, EntityID& owner)
{
    owner = EntityID::INVALID;
    AnimatorComponent* animator = nullptr;
    for (auto* ancestor = &object; ancestor; ancestor = ancestor->GetParent())
        if ((animator = ancestor->GetComponent<AnimatorComponent>())) {
            owner = ancestor->GetID();
            break;
        }
    return animator;
}

/// @brief ボーンベイクの再生状態 (クリップ・フレーム・補間重み) が受理時点と同じか。
bool MatchesAcceptedBake(const AnimatorComponent& animator, const OwnedBakeWitness& witness)
{
    const auto& bake = animator.boneBake;
    const bool bakedSignature = bake.active && bake.source != nullptr;
    if (bakedSignature != witness.active) {
        return false;
    }
    return !bakedSignature || (animator.boneBakeMode == witness.mode && bake.generation == witness.generation
        && bake.source == witness.source && bake.target == witness.target
        && bake.frame.first == witness.first && bake.frame.second == witness.second && std::bit_cast<uint32_t>(bake.frame.alpha) == witness.alpha
        && bake.targetFrame.first == witness.targetFirst && bake.targetFrame.second == witness.targetSecond
        && std::bit_cast<uint32_t>(bake.targetFrame.alpha) == witness.targetAlpha && std::bit_cast<uint32_t>(bake.blendWeight) == witness.blend);
}

/// @brief 有効状態・モデル・サブメッシュ数、祖先の Animator と姿勢の行列、ボーンベイクの状態が受理時点と同じか。
/// @note 姿勢の行列はバイト単位で比べる。
bool MatchesAcceptedPose(SkinningPassState& pass, const PendingPublication& publication,
    const SkinnedMeshRenderer& component, GameObject& object)
{
    auto& scene = pass.inputs.scene;
    // 受理時点との照合 (1/3): 有効状態・モデル・サブメッシュ数が受理時点と同じかを確かめる。
    const bool sameRenderer = component.enabled && object.activeInHierarchy() && component.model == publication.model
        && component.model && component.model->meshes.size() == publication.modelMeshCount
        && component.SubmeshCount() == publication.slotCount;
    if (!sameRenderer) {
        return false;
    }
    // 受理時点との照合 (2/3): 祖先の Animator と、その姿勢の行列が受理時点とバイト単位で同じかを確かめる。
    EntityID animatorOwner = EntityID::INVALID;
    AnimatorComponent* animator = FindAncestorAnimator(object, animatorOwner);
    if (!(animatorOwner == publication.animator
        && (!animator || scene.GetComponentLifetime<AnimatorComponent>(animatorOwner) == publication.animatorLifetime))) {
        return false;
    }
    const auto* currentPose = animator && !animator->boneMatrices.empty() ? &animator->boneMatrices
        : component.model && component.model->skeleton && !component.model->skeleton->referencePose.empty()
            ? &component.model->skeleton->referencePose : nullptr;
    if (!(currentPose && currentPose->size() == publication.pose.size())
        || std::memcmp(currentPose->data(), publication.pose.data(), publication.pose.size() * sizeof(math::Matrix4)) != 0) {
        return false;
    }
    // 受理時点との照合 (3/3): ボーンベイクの再生状態が受理時点と同じかを確かめる。
    return !animator || MatchesAcceptedBake(*animator, publication.bake);
}

/// @brief 1 つの submesh の入力・出力バッファが、受理時点と実行側の受領記録に一致するか。
/// @note 受理した CPU メタデータは変化の手掛かりに限り、GPU 書き込みの成功は実行側の受領記録で確認する。
bool MatchesAcceptedSlot(renderer::ResourceManager& resources, const renderer::RenderSkinningBatchReceipt& receipt,
    const SkinnedMeshRenderer& component, const OwnedSlotWitness& slot)
{
    const auto* mesh = component.SubmeshMesh(slot.slot);
    renderer::BufferResourceMetadata metadata;
    const bool sameInput = component.SubmeshAt(slot.slot) == slot.submesh && mesh == slot.mesh && mesh
        && mesh->cpuSkinnedVertices.size() == slot.vertices
        && component.ResolveSlotVertexBuffer(slot.slot, mesh->vertexBuffer) == slot.source
        && slot.submesh < component.skinnedVertexBuffers.size() && component.skinnedVertexBuffers[slot.submesh] == slot.output
        && resources.Buffers().GetMetadata(slot.source, metadata) && metadata.contentVersion == slot.acceptedSourceVersion
        && slot.acceptedSourceVersion != 0 && slot.requestIndex < receipt.writes.size();
    if (!sameInput) {
        return false;
    }
    const auto& write = receipt.writes[slot.requestIndex];
    renderer::BufferResourceMetadata outputMetadata;
    return write.output == slot.output && write.recorded && write.resultingVersion > write.previousVersion
        && resources.Buffers().GetMetadata(slot.output, outputMetadata) && outputMetadata.gpuWritable
        && outputMetadata.stride == sizeof(renderer::Vertex) && outputMetadata.sizeBytes / sizeof(renderer::Vertex) >= slot.vertices;
}

/// @brief 受理時点との照合 (4/4): 実行側の受領記録と、各サブメッシュの入力・出力バッファの状態が一致するか。
bool MatchesBatchReceipt(SkinningPassState& pass, const PendingPublication& publication, const SkinnedMeshRenderer& component)
{
    const auto& receipt = pass.inputs.batchReceipt;
    if (!(receipt.ownedPath && receipt.resourceInstance == publication.resourceOwner && receipt.resourceEpoch == publication.resourceEpoch
        && receipt.resourceFrame == publication.resourceFrame)) {
        return false;
    }
    for (const auto& slot : publication.slots) {
        if (!MatchesAcceptedSlot(pass.inputs.resources, receipt, component, slot)) {
            return false;
        }
    }
    return true;
}

/// @brief 受理時点と同じ状態の Renderer だけを公開し、違えば公開状態を失効させる。
void ConfirmOwnedPublication(SkinningPassState& pass, const PendingPublication& publication)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    if (publication.sceneGeneration != inputs.scene.GetRenderSceneGeneration() || publication.frame != inputs.frameCount
        || publication.resourceOwner != resources.GetInstanceId() || !publication.resourceEpoch.IsCurrent(resources)
        || publication.resourceFrame != resources.Lifetime().FrameStamp()) {
        return;
    }
    auto* component = inputs.scene.GetComponent<SkinnedMeshRenderer>(publication.owner);
    // コンポーネントの再解決: 受理時点と同じ Scene・資源・フレームの公開だけを対象にし、同じ所有者のコンポーネントを引き直す。
    auto* object = inputs.scene.GetGameObject(publication.owner);
    if (!component || !object || inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(publication.owner) != publication.componentLifetime) {
        return;
    }
    // 入れ子のパスが新しいポーズを公開していたら、外側のパスはその公開状態を失効させない。
    if (component->gpuSkinningContent != publication.content) {
        return;
    }
    // 1 つでも違えば公開せず、公開状態を失効させる。
    if (!MatchesAcceptedPose(pass, publication, *component, *object) || !MatchesBatchReceipt(pass, publication, *component)) {
        InvalidatePublication(*component);
        return;
    }
    component->gpuSkinnedThisFrame = true;
    component->gpuSkinningFrame = publication.frame;
    component->gpuSkinningVertexCount = publication.vertices;
    component->gpuSkinningDispatchCount = publication.dispatches;
    if (pass.trace) {
        ++pass.trace->nativePublishedRenderers;
    }
}

}

/// @note 所有バッチの実行後に、現在の Scene・資源・姿勢・入力が受理時点と一致する Renderer だけを公開する。
void ConfirmOwnedBatchPublications(SkinningPassState& pass)
{
    // 戻り値のない Dispatch では成否を判断せず、バックエンドが DIRECT キューの書き込みを公開したときだけ版を進める。
    if (!pass.ownedBatchRequested) {
        return;
    }
    // 同期パス中もシーンと資源管理者は呼び出し側が所有する。Win32 メッセージによる再入後にコンポーネントを解決し直す。
    for (const auto& publication : pass.pendingPublications) {
        ConfirmOwnedPublication(pass, publication);
    }
}

} // namespace fbzz::scene::skinning_preparation_detail
