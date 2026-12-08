/// @file    SkinningRendererCollection.cpp
/// @brief   スキン付き Renderer の候補列挙と、Renderer ごとの準備開始・待機後の再検証。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note SkinningRequestPreparation.cpp (旧 SceneSkinningComputePass.cpp) から、候補の収集と参照ポーズの準備を分けた。振る舞いは変えていない。
#include "SkinningPreparationInternal.hpp"
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/RHI/Geometry/SkinningPolicy.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <algorithm>
#include <iterator>
#include <limits>
#include <memory>
#include <vector>

namespace fbzz::scene {

static_assert(asset::MAX_SKINNING_BONES == renderer::RENDER_SKINNING_BONES);

void PrepareViewSkinning(Scene& scene, renderer::IRenderer& renderer, renderer::ResourceManager& resources)
{
    const auto& skinning = resources.Lifetime().AcquireOwnedSystem<renderer::SkinningComputeResources>();
    FBZZ_PROFILE_SCOPE("RenderSystem::SkinningPreparation");
    const bool canReadAhead = renderer::UseSkinningWaitOptimization() && renderer::UseOwnedSkinningBatch()
        && resources.Get(skinning.skinningComputeCS) && resources.Get(skinning.skinningCB);
    bool hasReusableOutput = false;
    for (EntityID id : scene.GetEntities<SkinnedMeshRenderer>()) {
        const auto* smr = scene.GetComponent<SkinnedMeshRenderer>(id);
        if (!smr || !smr->model) {
            continue;
        }
        if (!resources.Get(smr->model->referencePoseCB)) {
            smr->model->referencePoseCB = {};
        }
        if (canReadAhead && !hasReusableOutput && smr->enabled && smr->lodVisible && smr->gpuSkinnedThisFrame
            && smr->skinnedBufferModel == smr->model) {
            const auto* object = scene.GetGameObject(id);
            hasReusableOutput = object && object->activeInHierarchy();
        }
    }
    if (hasReusableOutput) {
        // バッファーの読み取りは ResourceManager が先行パケットも含めて順序付ける。
        // ビュー準備と影の計算は、その読み取りまでワーカーと並行して進める。
        (void)renderer::TryStartOwnedSkinningReadAhead(renderer);
    }
}

/// @note 同じモデルの全インスタンスで 1 本のバインド姿勢パレットを共有する。
void PrepareReferencePoseBuffers(Scene& scene, renderer::ResourceManager& resources)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ReferencePoseBuffers");
    struct ReferencePoseData {
        math::Matrix4 bones[asset::MAX_SKINNING_BONES];
    };

    // シェーダー読込後に候補を取り直し、資源確保をまたいで Component 配列を借用しない。
    const auto candidates = scene.AcquireRendererCandidates(Scene::RendererEntitySet::SKINNED);
    const auto sceneGeneration = scene.GetRenderSceneGeneration();
    for (EntityID id : *candidates) {
        if (scene.GetRenderSceneGeneration() != sceneGeneration) {
            break;
        }
        const auto* smr = scene.GetComponent<SkinnedMeshRenderer>(id);
        if (!smr || !smr->model || !smr->model->skeleton || smr->model->referencePoseCB.IsValid()) {
            continue;
        }

        const auto* model = smr->model;
        const auto& refPose = model->skeleton->referencePose;
        if (refPose.empty()) {
            continue;
        }

        ReferencePoseData palette{};
        std::fill(std::begin(palette.bones), std::end(palette.bones), math::Matrix4::Identity());
        std::copy_n(refPose.begin(), (std::min)(refPose.size(), std::size(palette.bones)), palette.bones);

        const auto assetGeneration = asset::AssetManager::GetAssetGeneration();
        const auto resourceEpoch = resources.Lifetime().CurrentEpoch();
        const auto buffer = resources.Buffers().CreateConstant(sizeof(palette));
        if (!buffer.IsValid() || !resourceEpoch.IsCurrent(resources)) {
            continue;
        }

        // 確保中の再入でモデルが変わったり、別のパレットが先に公開されたりする。
        auto* current = scene.GetComponent<SkinnedMeshRenderer>(id);
        if (scene.GetRenderSceneGeneration() == sceneGeneration
            && asset::AssetManager::GetAssetGeneration() == assetGeneration
            && current && current->model == model && !current->model->referencePoseCB.IsValid()) {
            // 転送中に描画へ再入しても同じモデルの確保を繰り返さないよう、先にハンドルを公開する。
            current->model->referencePoseCB = buffer;
            resources.Update(buffer, &palette, sizeof(palette));
        } else {
            resources.Release(buffer);
        }
    }
}

namespace skinning_preparation_detail {

namespace {

/// @brief パスごとに借りる作業用配列のスタック。入れ子のパスが別の配列を使うよう、深さで管理する。
struct RendererWorklistPool {
    std::vector<std::unique_ptr<RendererWorklistStorage>> entries; ///< 確保済みの作業用配列。深さの添字で引く。
    size_t depth = 0; ///< 現在借りている配列の数。
};

RendererWorklistPool& WorklistPool()
{
    thread_local RendererWorklistPool pool;
    return pool;
}

}

RendererWorklistLease::RendererWorklistLease(Scene& scene)
    : m_candidates(scene.AcquireRendererCandidates(Scene::RendererEntitySet::SKINNED))
{
    auto& pool = WorklistPool();
    if (pool.depth == pool.entries.size()) {
        pool.entries.push_back(std::make_unique<RendererWorklistStorage>());
    }
    m_storage = pool.entries[pool.depth++].get();
}

RendererWorklistLease::~RendererWorklistLease()
{
    m_storage->bufferHandles.clear();
    m_storage->bufferStates.clear();
    --WorklistPool().depth;
}

void InvalidateCollectedRenderers(SkinningPreparationInputs& inputs, AnimationSkinningCpuRow* trace)
{
    // 型付きハンドルが非 null でも失効し得る。プログラムや CB がなければ、古い姿勢を現在の変形として公開しない。
    RendererWorklistLease worklist(inputs.scene);
    for (EntityID entity : worklist.Entities()) {
        if (auto* smr = inputs.scene.GetComponent<SkinnedMeshRenderer>(entity)) {
            if (trace) {
                ++trace->renderersVisited;
            }
            InvalidatePublication(*smr);
        }
    }
}

/// @note 描画対象でない Renderer や、姿勢を解決できない Renderer はここで打ち切る。
/// @note 出力配列は model->meshes と同じ添字で確保し、読み取り対象のバッファ列挙までを行う。
StageResult BeginRenderer(SkinningPassState& pass, RendererStep& step)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto* trace = pass.trace;
    const auto& demand = pass.demand;
    const bool rayDemand = pass.rayDemand;
    const EntityID entity = step.entity;
    auto*& smr = step.smr;
    auto*& anim = step.anim;
    auto& animatorEntity = step.animatorEntity;
    auto*& matrices = step.matrices;
    auto& meshCount = step.meshCount;
    auto& bufferHandles = step.bufferHandles;
    auto& bufferStates = step.bufferStates;
    auto& readSceneGeneration = step.readSceneGeneration;
    auto& readComponentLifetime = step.readComponentLifetime;
    auto& readResourceOwner = step.readResourceOwner;
    auto& readResourceEpoch = step.readResourceEpoch;
    auto& readResourceFrame = step.readResourceFrame;
    auto& readModel = step.readModel;
    auto& readSlotCount = step.readSlotCount;

    auto* object = inputs.scene.GetGameObject(entity);
    if (!object) {
        return StageResult::DONE;
    }
    // 描画対象の判定: Renderer が有効で、可視な LOD かレイ用の要求を持つときだけ先へ進む。
    // 条件を満たさなければ、この Renderer の準備を打ち切る。
    step.object = object;
    auto& go = *object;
    if (!go.activeInHierarchy()) {
        return StageResult::DONE;
    }
    smr = go.GetComponent<SkinnedMeshRenderer>();
    if(trace && smr) {
        ++trace->renderersVisited;
    }
    if (!smr || !smr->enabled || (!smr->lodVisible && !rayDemand) || !smr->model) {
        return StageResult::DONE;
    }

    if(trace) {
        // 計測: 出力の要求元と入力の種別ごとに Renderer の数を数える。
        ++trace->renderersEligible;
        ++trace->legacyEnteredRenderers;
        const auto observation=skinning_demand_detail::ObserveRendererDemand(inputs.legacyContext,go,*smr,demand);
        ++trace->demandObservedRenderers;
        if(observation.provisionalColorExcluded) {
            ++trace->provisionalColorExcludedRenderers;
        }
        if(observation.conservativeNonColorRequired) {
            ++trace->conservativeNonColorRequiredRenderers;
        }
        if(observation.provisionalColorExcluded && !observation.conservativeNonColorRequired) {
            ++trace->provisionalNoKnownConsumerRenderers;
        }
        for(uint32_t reason=0;reason<skinning_demand_detail::REASON_COUNT;++reason)
            if((observation.reasons&(uint32_t{1}<<reason))!=0) {
                ++trace->outputDemandReasonRenderers[reason];
            }
        for(uint32_t flag=0;flag<skinning_demand_detail::INPUT_FLAG_COUNT;++flag)
            if((observation.inputFlags&(uint32_t{1}<<flag))!=0) {
                ++trace->inputObservedRenderers[flag];
            }
    }

    // ポーズの解決: 祖先から Animator を探し、その行列かスケルトンの基準姿勢を使う。
    // どちらも無ければ、レイ用に未変形の出力を公開しないよう状態を戻して打ち切る。
    anim = nullptr;
    animatorEntity = EntityID::INVALID;
    for (GameObject* current = &go; current; current = current->GetParent()) {
        if (auto* candidate = current->GetComponent<AnimatorComponent>()) {
            anim = candidate;
            animatorEntity = current->GetID();
            break;
        }
    }
    matrices = anim && !anim->boneMatrices.empty() ? &anim->boneMatrices
        : smr->model->skeleton && !smr->model->skeleton->referencePose.empty()
            ? &smr->model->skeleton->referencePose : nullptr;
    if (!matrices) {
        // ポーズ未解決時に、レイ用として単位行列や未変形頂点を公開しない。
        smr->gpuSkinnedThisFrame = false;
        smr->gpuSkinningFrame = (std::numeric_limits<uint64_t>::max)();
        smr->gpuSkinningVertexCount = 0;
        smr->gpuSkinningDispatchCount = 0;
        smr->gpuSkinningContent.clear();
        smr->preparedSkinning.reset();
        smr->preparedSkinningRows.clear();
        smr->preparedSkinningFrame = (std::numeric_limits<uint64_t>::max)();
        return StageResult::DONE;
    }

    // モデルが差し替わったら、旧モデルの頂点数で確保したバッファを捨てる。
    if (smr->skinnedBufferModel != smr->model) {
        for (auto& handle : smr->skinnedVertexBuffers)
            if (handle.IsValid()) {
                if(trace) {
                    ++trace->outputReleaseCalls;
                }
                resources.Release(handle.Get());
            }
        smr->skinnedVertexBuffers.clear();
        smr->skinnedBufferModel = smr->model;
        smr->gpuSkinnedThisFrame = false;
        smr->gpuSkinningFrame = (std::numeric_limits<uint64_t>::max)();
        smr->gpuSkinningVertexCount = 0;
        smr->gpuSkinningDispatchCount = 0;
        smr->gpuSkinningContent.clear();
    }

    // 出力バッファ配列は model->meshes と同じ添字で確保する。ローカルスロット数まで
    // 詰めないのは、ShadowPass / ForwardPass も同じ添字で引くため。多少の空きスロット
    // より、添字が 1 つに定まっていることを優先する。
    // 読み取り対象の列挙: 待機後の照合に使う識別情報を控え、入力頂点と出力頂点のバッファを列挙する。
    meshCount = smr->model->meshes.size();
    smr->skinnedVertexBuffers.resize(meshCount);

    readSceneGeneration = inputs.scene.GetRenderSceneGeneration();
    readComponentLifetime = inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(entity);
    readResourceOwner = resources.GetInstanceId();
    readResourceEpoch = resources.Lifetime().CurrentEpoch();
    readResourceFrame = resources.Lifetime().FrameStamp();
    readModel = smr->model;
    readSlotCount = smr->SubmeshCount();
    bufferHandles.clear();
    for (size_t slot = 0; slot < readSlotCount; ++slot) {
        const auto* mesh = smr->SubmeshMesh(slot);
        bufferHandles.push_back(mesh ? smr->ResolveSlotVertexBuffer(slot, mesh->vertexBuffer)
                                     : renderer::ResourceHandle<renderer::BufferTag>{});
        bufferHandles.push_back(mesh ? smr->ResolveSlotSkinnedVertexBuffer(slot)
                                     : renderer::ResourceHandle<renderer::BufferTag>{});
    }
    bufferStates.resize(bufferHandles.size());
    return StageResult::NEXT;
}

/// @note 待機中にシーン編集が起き得るため、待機前に控えた識別情報と現在の Scene・資源が一致するかを検証する。
/// @note 一致しなければ、その Renderer の準備を打ち切る。
StageResult ResumeAfterBufferRead(SkinningPassState& pass, RendererStep& step)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto& bufferReads = pass.bufferReads;
    const bool packed = pass.packed;
    const bool rayDemand = pass.rayDemand;
    auto& bakeRequests = pass.bakeRequests;
    const EntityID entity = step.entity;
    auto& go = *step.object;
    auto* object = step.object;
    auto*& smr = step.smr;
    auto*& anim = step.anim;
    auto& animatorEntity = step.animatorEntity;
    auto*& matrices = step.matrices;
    auto& meshCount = step.meshCount;
    auto& bufferHandles = step.bufferHandles;
    auto& bufferStates = step.bufferStates;
    auto& readSceneGeneration = step.readSceneGeneration;
    auto& readComponentLifetime = step.readComponentLifetime;
    auto& readResourceOwner = step.readResourceOwner;
    auto& readResourceEpoch = step.readResourceEpoch;
    auto& readResourceFrame = step.readResourceFrame;
    auto& readModel = step.readModel;
    auto& readSlotCount = step.readSlotCount;
    auto& useBufferStates = step.useBufferStates;

    // 待機後の再検証: バッファの状態を読み、待機中に Scene や資源が変わっていないかを確かめる。
    // 変わっていれば、この Renderer の準備を打ち切る。
    bufferReads.Read(bufferHandles, bufferStates);
    // 待機中にシーン編集が発生し得るため、コンポーネント配列を再取得して待機前の識別情報を検証する。
    auto* resumedObject = inputs.scene.GetGameObject(entity);
    auto* resumedRenderer = inputs.scene.GetComponent<SkinnedMeshRenderer>(entity);
    const bool sameComponent = inputs.scene.GetRenderSceneGeneration() == readSceneGeneration
        && resumedObject == object && resumedRenderer
        && inputs.scene.GetComponentLifetime<SkinnedMeshRenderer>(entity) == readComponentLifetime;
    if (!sameComponent) {
        return StageResult::DONE;
    }

    // 同じコンポーネントでも、資源管理元・世代・フレームが変われば待機前の読み取り結果を使わない。
    const bool sameResourceFrame = resources.GetInstanceId() == readResourceOwner
        && readResourceEpoch.IsCurrent(resources) && resources.Lifetime().FrameStamp() == readResourceFrame;
    if (!sameResourceFrame) {
        return StageResult::DONE;
    }

    smr = resumedRenderer;
    if (smr->model != readModel) {
        if (smr->skinnedBufferModel != smr->model) {
            InvalidatePublication(*smr);
        }
        return StageResult::DONE;
    }
    if (!go.activeInHierarchy() || !smr->enabled || (!smr->lodVisible && !rayDemand) || !smr->model) {
        return StageResult::DONE;
    }
    if (smr->model->meshes.size() != meshCount) {
        InvalidatePublication(*smr);
        return StageResult::DONE;
    }
    // コンポーネントやモデルの寿命が変わらなくても、待機中に出力スロットが削除される場合がある。
    if (smr->skinnedVertexBuffers.size() < meshCount) {
        smr->skinnedVertexBuffers.resize(meshCount);
    }
    // バッファ状態の再利用可否: サブメッシュの構成とバッファが待機前と同じときだけ、読み取った状態を使う。
    useBufferStates = smr->model == readModel && smr->SubmeshCount() == readSlotCount;
    for (size_t slot = 0; useBufferStates && slot < readSlotCount; ++slot) {
        const auto* mesh = smr->SubmeshMesh(slot);
        useBufferStates = (mesh ? smr->ResolveSlotVertexBuffer(slot, mesh->vertexBuffer)
                               : renderer::ResourceHandle<renderer::BufferTag>{}) == bufferHandles[slot * 2]
            && (mesh ? smr->ResolveSlotSkinnedVertexBuffer(slot)
                     : renderer::ResourceHandle<renderer::BufferTag>{}) == bufferHandles[slot * 2 + 1];
    }
    // 待機でポーズ配列の位置が変わり得るため、GPU 資源の取得後に現在の所有者を解決する。
    anim = nullptr;
    animatorEntity = EntityID::INVALID;
    for (GameObject* current = &go; current; current = current->GetParent()) {
        if (auto* candidate = current->GetComponent<AnimatorComponent>()) {
            anim = candidate;
            animatorEntity = current->GetID();
            break;
        }
    }
    // 待機後のポーズ再取得: ベイク再生の要求を登録し、行列の参照先を改めて解決する。
    if (packed && anim && anim->boneBake.active && anim->boneBakeMode >= static_cast<int>(BoneBakeMode::GPU_SHARED)) {
        bakeRequests.push_back({UINT32_MAX, &anim->boneBake, smr->model, animatorEntity, inputs.scene.GetComponentLifetime<AnimatorComponent>(animatorEntity)});
    }
    matrices = anim && !anim->boneMatrices.empty() ? &anim->boneMatrices
        : smr->model->skeleton && !smr->model->skeleton->referencePose.empty()
            ? &smr->model->skeleton->referencePose : nullptr;
    if (!matrices) {
        InvalidatePublication(*smr);
        return StageResult::DONE;
    }
    return StageResult::NEXT;
}

} // namespace skinning_preparation_detail

} // namespace fbzz::scene
