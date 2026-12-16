/// @file    SkinningBatchPublication.cpp
/// @brief   スキニングのバッチを実行した後、受理時点から変わっていない Renderer の出力を公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SkinningPreparationInternal.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fbzz::scene::skinning_preparation_detail {

namespace {

/// @brief ボーンベイクの再生状態 (クリップ・フレーム・補間重み) が受理時点と同じか。
bool MatchesAcceptedBake(const AnimatorComponent& animator, const BakeWitness& witness)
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
    const auto owner = FindAnimatorOwner(object);
    const EntityID animatorOwner = owner.object ? owner.object->GetID() : EntityID::INVALID;
    AnimatorComponent* animator = owner.animator;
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
    const SkinnedMeshRenderer& component, const SlotWitness& slot)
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
    if (receipt.resourceEpoch != publication.resourceEpoch || receipt.resourceFrame != publication.resourceFrame) {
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
void ConfirmPublication(SkinningPassState& pass, const PendingPublication& publication)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    if (publication.sceneGeneration != inputs.scene.GetRenderSceneGeneration() || publication.frame != inputs.frameCount
        || !publication.resourceEpoch.IsCurrent(resources)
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

/// @note 実行後に、現在の Scene・資源・姿勢・入力が受理時点と一致する Renderer だけを公開する。
void ConfirmBatchPublications(SkinningPassState& pass)
{
    // Dispatch を積めたかではなく、出力バッファの内容版が進んだという受領記録 (MatchesBatchReceipt) で書き込みを確かめる。
    // 同期パス中もシーンと資源管理者は呼び出し側が所有する。Win32 メッセージによる再入後にコンポーネントを解決し直す。
    for (const auto& publication : pass.pendingPublications) {
        ConfirmPublication(pass, publication);
    }
}

} // namespace fbzz::scene::skinning_preparation_detail
