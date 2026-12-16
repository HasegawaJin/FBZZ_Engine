/// @file    SkinningOutputDemand.cpp
/// @brief   GPU 変形需要を観測し、外部コールバックの前に準備済み出力を確定する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "SkinningOutputDemand.hpp"
#include "SkinningPreparedOutput.hpp"
#include "SkinningComputeCache.hpp"
#include "../../Passes/Geometry/SceneGeometryPasses.hpp"
#include <algorithm>

#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <Graphics/RHI/Geometry/PreparedSkinning.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningDemand.hpp>
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>
#include <Graphics/Frame/Visibility/RenderVisibility.hpp>
#include <Graphics/RHI/Geometry/SkinningPolicy.hpp>
#include <cmath>
#include <limits>
#include <utility>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>

namespace fbzz::scene {

namespace skinning_demand_detail {
namespace {
thread_local const RenderViewInputs* s_demandContext=nullptr;
thread_local uint32_t s_demandDepth=0;
bool IsFinite(const math::Matrix4& value)
{
    for(const auto& row:value.m)for(float element:row)if(!std::isfinite(element))return false;
    return true;
}
bool SafeWorldTransform(const Transform& transform)
{
    if(!IsFinite(transform.worldPosition) || !IsFinite(transform.worldScale)) {
        return false;
    }
    const auto& rotation=transform.worldRotation;
    if(!std::isfinite(rotation.x) || !std::isfinite(rotation.y)
        || !std::isfinite(rotation.z) || !std::isfinite(rotation.w)) {
        return false;
    }
    const float squared=rotation.x*rotation.x+rotation.y*rotation.y+rotation.z*rotation.z+rotation.w*rotation.w;
    // Matrix4::TRS は四元数を正規化するため、ゼロ長で契約違反になる前に除外する。
    return std::isfinite(squared) && squared>math::EPSILON*math::EPSILON;
}
bool StoredPoseBounds(GameObject& object,const SkinnedMeshRenderer& skin,renderer::WorldBounds& bounds)
{
    const AnimatorComponent* animator=nullptr;
    GameObject* owner=nullptr;
    for(GameObject* current=&object;current;current=current->GetParent()) {
        if (const auto* candidate = current->GetComponent<AnimatorComponent>()) {
            animator = candidate;
            owner = current;
            break;
        }
    }
    // 暫定診断でも、バインド姿勢の境界だけでは現在の CPU 姿勢が存在するとは判断できない。
    if(!animator || !owner || !IsFinite(animator->skinnedBoundsCenter)
        || !std::isfinite(animator->skinnedBoundsRadius) || animator->skinnedBoundsRadius<=0
        || !SafeWorldTransform(owner->transform)) {
        return false;
    }
    for(size_t slot=0;slot<skin.SubmeshCount();++slot) {
        const auto* mesh=skin.SubmeshMesh(slot);
        if(!mesh || !std::isfinite(mesh->boundsRadius)) {
            return false;
        }
    }
    if(!IsFinite(owner->transform.GetWorldMatrix())) {
        return false;
    }
    return ComputeSkinnedWorldBounds(object,skin,bounds) && IsFinite(bounds.center)
        && std::isfinite(bounds.radius) && bounds.radius>0;
}
/// @brief 重みの map を調べ、非有限の値があれば nonfinite、有限の非ゼロがあれば nonzero のフラグを立てる。
void AccumulateWeightFlags(const auto& map,InputFlag nonzero,InputFlag nonfinite,uint32_t& flags)
{
    for(const auto& entry:map) {
        if(!std::isfinite(entry.second)) {
            flags|=InputBit(nonfinite);
        } else if (entry.second != 0.0f) {
            flags |= InputBit(nonzero);
        }
    }
}

/// @brief 要求と適用済みの重みを、ビットまで比べて差があるか。
bool MorphWeightsDifferBitwise(const SkinnedMeshRenderer& skin)
{
    if(skin.morphWeights.size()!=skin.appliedMorphWeights.size()) {
        return true;
    }
    for(const auto& entry:skin.morphWeights) {
        const auto found=skin.appliedMorphWeights.find(entry.first);
        if(found==skin.appliedMorphWeights.end() || std::bit_cast<uint32_t>(entry.second)!=std::bit_cast<uint32_t>(found->second)) {
            return true;
        }
    }
    return false;
}

/// @brief 重みの map と頂点バッファの配列の存在、重みの値の性質、要求と適用済みの差のフラグを集める。
uint32_t ObserveMorphContainers(const SkinnedMeshRenderer& skin)
{
    uint32_t flags=0;
    if(!skin.morphWeights.empty()) {
        flags|=InputBit(InputFlag::WEIGHT_MAP_PRESENT);
    }
    if(!skin.appliedMorphWeights.empty()) {
        flags|=InputBit(InputFlag::APPLIED_MAP_PRESENT);
    }
    if(!skin.morphVertexBuffers.empty()) {
        flags|=InputBit(InputFlag::BUFFER_VECTOR_PRESENT);
    }
    AccumulateWeightFlags(skin.morphWeights,InputFlag::WEIGHT_FINITE_NONZERO,InputFlag::WEIGHT_NONFINITE,flags);
    AccumulateWeightFlags(skin.appliedMorphWeights,InputFlag::APPLIED_WEIGHT_FINITE_NONZERO,InputFlag::APPLIED_WEIGHT_NONFINITE,flags);
    if(skin.morphWeights!=skin.appliedMorphWeights) {
        flags|=InputBit(InputFlag::REQUESTED_APPLIED_DIFFER);
    }
    if(MorphWeightsDifferBitwise(skin)) {
        flags|=InputBit(InputFlag::REQUESTED_APPLIED_BITWISE_DIFFER);
    }
    for(const auto& handle:skin.morphVertexBuffers)
        if (handle.IsValid()) {
            flags |= InputBit(InputFlag::LOGICAL_BUFFER_HANDLE_PRESENT);
            break;
        }
    return flags;
}

/// @brief map に target の名前の重みがあれば、その性質のフラグを立てる。
void AccumulateTargetWeightFlag(const auto& map,const auto& targetName,InputFlag nonzero,InputFlag nonfinite,uint32_t& flags)
{
    const auto found=map.find(targetName);
    if(found==map.end()) {
        return;
    }
    if(!std::isfinite(found->second)) {
        flags|=InputBit(nonfinite);
    } else if (found->second != 0.0f) {
        flags |= InputBit(nonzero);
    }
}

/// @brief 選ばれた submesh ごとに、モーフの経路・入力元の差・ターゲットの重みのフラグを集める。
uint32_t ObserveSelectedMorphSubmeshes(const SkinnedMeshRenderer& skin)
{
    uint32_t flags=0;
    for(size_t slot=0;slot<skin.SubmeshCount();++slot) {
        const auto* mesh=skin.SubmeshMesh(slot);
        if(!mesh) {
            continue;
        }
        const uint32_t index=skin.SubmeshAt(slot);
        if(index<skin.morphVertexBuffers.size() && skin.morphVertexBuffers[index].IsValid()) {
            flags|=InputBit(InputFlag::SELECTED_MORPH_PATH);
            if(skin.morphVertexBuffers[index]!=mesh->vertexBuffer) {
                flags|=InputBit(InputFlag::SELECTED_SOURCE_DIFFERS_FROM_BASE);
            }
        }
        if(!mesh->morphTargets.empty()) {
            flags|=InputBit(InputFlag::SELECTED_TARGET_PRESENT);
        }
        for(const auto& target:mesh->morphTargets) {
            AccumulateTargetWeightFlag(skin.morphWeights,target.name,InputFlag::SELECTED_TARGET_REQUESTED_NONZERO,InputFlag::SELECTED_TARGET_REQUESTED_NONFINITE,flags);
            AccumulateTargetWeightFlag(skin.appliedMorphWeights,target.name,InputFlag::SELECTED_TARGET_APPLIED_NONZERO,InputFlag::SELECTED_TARGET_APPLIED_NONFINITE,flags);
        }
    }
    return flags;
}

/// @brief 集めたフラグから、重みがすべて有限のゼロ、またはベクトルの存在だけという派生フラグを足す。
uint32_t AddDerivedMorphFlags(uint32_t flags)
{
    constexpr uint32_t maps=InputBit(InputFlag::WEIGHT_MAP_PRESENT)|InputBit(InputFlag::APPLIED_MAP_PRESENT);
    constexpr uint32_t nonzeroOrNonfinite=InputBit(InputFlag::WEIGHT_FINITE_NONZERO)|InputBit(InputFlag::WEIGHT_NONFINITE)
        |InputBit(InputFlag::APPLIED_WEIGHT_FINITE_NONZERO)|InputBit(InputFlag::APPLIED_WEIGHT_NONFINITE);
    if((flags&maps)!=0 && (flags&nonzeroOrNonfinite)==0) {
        flags|=InputBit(InputFlag::MAPS_ALL_FINITE_ZERO);
    }
    if((flags&maps)==0 && (flags&InputBit(InputFlag::BUFFER_VECTOR_PRESENT))!=0
        && (flags&InputBit(InputFlag::LOGICAL_BUFFER_HANDLE_PRESENT))==0) {
        flags|=InputBit(InputFlag::VECTOR_PRESENCE_ONLY);
    }
    return flags;
}

uint32_t ObserveMorphContainersAndSelection(const SkinnedMeshRenderer& skin)
{
    return AddDerivedMorphFlags(ObserveMorphContainers(skin)|ObserveSelectedMorphSubmeshes(skin));
}

bool FiniteCullingView(const RenderViewInputs& context)
{
    if(!IsFinite(context.camera.m_position) || !IsFinite(context.cullCameraForward)
        || !std::isfinite(context.cullingBoundsPadding) || !std::isfinite(context.cullMaxDistance)
        || !std::isfinite(context.cullProjScaleY) || !std::isfinite(context.smallObjectScreenHeight)) {
        return false;
    }
    if(context.hasLayerCullDistances)
        for(float distance:context.cullLayerDistances)if(!std::isfinite(distance))return false;
    if(context.frustumCullingEnabled && context.cullingView.frustum)
        for(int index=0;index<math::Frustum::PLANE_COUNT;++index) {
            const auto plane=context.cullingView.frustum->GetPlane(index);
            if(!IsFinite(plane.normal) || !std::isfinite(plane.distance)) {
                return false;
            }
        }
    return true;
}
}
OutputDemandScope::OutputDemandScope(const RenderViewInputs& context):m_previous(s_demandContext)
{
    s_demandContext = &context;
    ++s_demandDepth;
}
OutputDemandScope::~OutputDemandScope()
{
    s_demandContext = m_previous;
    --s_demandDepth;
}
bool IsOutputDemandScoped(const RenderViewInputs& context)
{
    return s_demandContext==&context && s_demandDepth==1;
}
namespace {

/// @brief シーン全体の要求 (影・レイ・オブジェクトマスク) を調べる。
void ObserveGlobalDemand(const RenderViewInputs& context, SceneDemandSnapshot& result)
{
    result.scopeActive=IsOutputDemandScoped(context);
    if(!result.scopeActive) {
        result.globalReasons|=Bit(Reason::UNSCOPED_OR_REENTRY);
    }
    result.shadowRequested=context.settings.shadow.enabled
        && (context.Lighting().shadowStrength>0 || context.settings.volumetricLight.enabled || context.Lighting().punctualShadowViewCount>0);
    result.rayRequested = RenderExtensionRegistry::Instance().NeedsSceneInputs(context);
    if(result.rayRequested) {
        result.globalReasons|=Bit(Reason::RAY);
    }
    if(context.objectMaskEnabled || !context.settings.selection.objectMaskRequests.empty()) {
        result.globalReasons|=Bit(Reason::OBJECT_MASK);
    }
}

/// @brief 有効なリフレクションプローブとライトプローブボリュームを数え、GI の要求を調べる。
void ObserveProbeDemand(const RenderViewInputs& context, SceneDemandSnapshot& result)
{
    auto& scene=context.scene;
    for(EntityID id:scene.GetEntities<ReflectionProbeComponent>()) {
        const auto* object = scene.GetGameObject(id);
        const auto* probe = scene.GetComponent<ReflectionProbeComponent>(id);
        if(object && object->activeInHierarchy() && probe && probe->enabled) {
            ++result.activeReflectionProbes;
            if(probe->captureMode==ReflectionProbeCaptureMode::DynamicScene) {
                ++result.activeReflectionSceneProbes;
            }
        }
    }
    const auto& capture=renderer::ReadPart<renderer::ProbeCaptureResources>(context);
    const bool canBake=capture.lightProbeProjectCS.IsValid() && capture.lightProbeProjectCB.IsValid()
        && capture.lightProbeCaptureFrameCB.IsValid() && capture.lightProbeCaptureAdvancedCB.IsValid();
    for(EntityID id:scene.GetEntities<LightProbeVolumeComponent>()) {
        const auto* object = scene.GetGameObject(id);
        const auto* volume = scene.GetComponent<LightProbeVolumeComponent>(id);
        if(object && object->activeInHierarchy() && volume && volume->enabled) {
            ++result.activeLightProbeVolumes;
            if(canBake) {
                ++result.activeLightProbeBakeConsumers;
            }
        }
    }
    if(result.activeReflectionSceneProbes || result.activeLightProbeBakeConsumers) {
        result.globalReasons|=Bit(Reason::PROBE_GI);
    }
}

/// @brief 有効なインスタンスメッシュと、アダプターを持つ有効なマネージドスクリプトを数える。
/// @note 静的インスタンスの抽出はスキンドメッシュが所有する変形バッファを解決しないため、シーン内の存在と実際の需要を区別する。
void ObserveInstancedAndScriptDemand(Scene& scene, SceneDemandSnapshot& result)
{
    for(EntityID id:scene.GetEntities<InstancedMeshComponent>()) {
        const auto* object = scene.GetGameObject(id);
        const auto* instances = scene.GetComponent<InstancedMeshComponent>(id);
        if(object && object->activeInHierarchy() && instances && instances->m_enabled) {
            ++result.activeInstancedComponents;
        }
    }
    for(EntityID id:scene.GetEntities<ScriptComponent>()) {
        const auto* object = scene.GetGameObject(id);
        const auto* scripts = scene.GetComponent<ScriptComponent>(id);
        if(!object || !object->activeInHierarchy() || !scripts) {
            continue;
        }
        for(const auto& entry:scripts->scripts) {
            if(!entry.script || !entry.script->enabled) {
                continue;
            }
            if(ManagedScriptRuntime::Instance().FindAdapter(entry.script.get())) {
                ++result.activeManagedScriptEntries;
            }
        }
    }
}

}

SceneDemandSnapshot ObserveSceneDemand(const RenderViewInputs& context)
{
    SceneDemandSnapshot result;
    auto& scene=context.scene;
    result.sceneObjects=scene.GameObjectCount();
    result.animatorComponents=scene.GetEntities<AnimatorComponent>().size();
    result.skinnedRendererComponents=scene.GetEntities<SkinnedMeshRenderer>().size();
    ObserveGlobalDemand(context,result);
    ObserveProbeDemand(context,result);
    ObserveInstancedAndScriptDemand(scene,result);
    return result;
}
namespace {

/// @brief 出力が要る理由の収集 (1/3): シーン全体の要求に、影・繊維など、この Renderer 固有の要求を足す。
void CollectRendererReasons(GameObject& object,const SkinnedMeshRenderer& skin,const SceneDemandSnapshot& scene,Observation& result)
{
    result.reasons = scene.globalReasons;
    if(scene.shadowRequested && skin.castShadows) {
        result.reasons|=Bit(Reason::SHADOW);
    }
    if(const auto* fiber=object.GetComponent<FiberComponent>();fiber && fiber->m_enabled) {
        result.reasons|=Bit(Reason::FIBER_OR_PROCEDURAL);
    }
}

/// @brief 出力が要る理由の収集 (2/3): モーフの入力と、祖先 Animator のボーンベイクの状態を調べる。
/// @note 入力元を選べないコンテナだけがある場合は、証明が済んでいない状態として扱う。
void CollectMorphAndBakeReasons(GameObject& object,const SkinnedMeshRenderer& skin,Observation& result)
{
    result.inputFlags=ObserveMorphContainersAndSelection(skin);
    if(result.HasInput(InputFlag::SELECTED_MORPH_PATH)) {
        result.reasons|=Bit(Reason::MORPH_OR_BAKE);
    }
    for(GameObject* current=&object;current;current=current->GetParent()) {
        if(const auto* animator=current->GetComponent<AnimatorComponent>()) {
            if(animator->boneBake.active) {
                result.reasons|=Bit(Reason::MORPH_OR_BAKE);
                result.inputFlags|=InputBit(InputFlag::BONE_BAKE_ACTIVE);
                if(animator->boneBake.source) {
                    result.inputFlags|=InputBit(InputFlag::BONE_BAKE_WITH_SOURCE);
                }
                if(animator->boneBakeMode>=static_cast<int>(BoneBakeMode::GPU_SHARED)) {
                    result.inputFlags|=InputBit(InputFlag::BONE_BAKE_GPU_MODE);
                }
            }
            break;
        }
    }
    constexpr uint32_t containers=InputBit(InputFlag::WEIGHT_MAP_PRESENT)|InputBit(InputFlag::APPLIED_MAP_PRESENT)|InputBit(InputFlag::BUFFER_VECTOR_PRESENT);
    if((result.inputFlags&containers)!=0 && !result.HasInput(InputFlag::SELECTED_MORPH_PATH) && !result.HasInput(InputFlag::BONE_BAKE_ACTIVE)) {
        // 存在しても入力元を選べなければ未確定として扱い、モーフの利用側には数えない。
        result.inputFlags|=InputBit(InputFlag::CONTAINERS_WITHOUT_SELECTED_MORPH_OR_BAKE);
        result.reasons|=Bit(Reason::INPUT_PROOF_PENDING);
    }
    constexpr uint32_t nonColorReasons=Bit(Reason::SHADOW)|Bit(Reason::RAY)|Bit(Reason::OBJECT_MASK)|Bit(Reason::PROBE_GI)
        |Bit(Reason::FIBER_OR_PROCEDURAL)|Bit(Reason::MORPH_OR_BAKE)|Bit(Reason::UNSCOPED_OR_REENTRY);
    result.conservativeNonColorRequired=(result.reasons&nonColorReasons)!=0;
}

/// @brief レイヤー・材質スロットから、色パスで描かれ得る Renderer か。
bool IsColorPassCandidate(const RenderViewInputs& context,GameObject& object,const SkinnedMeshRenderer& skin)
{
    const uint32_t layer=static_cast<uint32_t>(object.layer);
    const bool inCullingMask=skin.lodVisible && layer<32 && (context.cullingMask&(uint32_t{1}<<layer))!=0;
    const auto* materials=object.GetComponent<MaterialComponent>();
    bool visibleSlot=false;
    for(size_t slot=0;slot<skin.SubmeshCount();++slot)
        if(skin.SubmeshMesh(slot) && (!materials || (materials->enabled && materials->SlotAt(slot).visible))) {
            visibleSlot = true;
            break;
        }
    return inCullingMask && visibleSlot;
}

/// @brief 保存済みの境界を、視錐台と距離のカリングで評価する。境界を確かめられなければ証明されていない理由を足し、見えるものとして扱う。
bool EvaluateColorVisibility(const RenderViewInputs& context,GameObject& object,const SkinnedMeshRenderer& skin,Observation& result)
{
    const uint32_t layer=static_cast<uint32_t>(object.layer);
    renderer::WorldBounds bounds{};
    if(!FiniteCullingView(context) || !StoredPoseBounds(object,skin,bounds)) {
        result.reasons|=Bit(Reason::UNPROVEN_BOUNDS);
        return true;
    }
    bounds.radius+=(std::max)(context.cullingBoundsPadding,0.0f);
    if(!std::isfinite(bounds.radius)) {
        result.reasons|=Bit(Reason::UNPROVEN_BOUNDS);
        return true;
    }
    const float layerDistance=context.cullLayerDistances[layer];
    const float distance=context.hasLayerCullDistances && layerDistance>0 ? layerDistance:context.cullMaxDistance;
    const renderer::RenderVisibilityQuery view{context.camera.m_position,context.cullCameraForward,
        context.frustumCullingEnabled?renderer::CullingFrustum(context.cullingView):nullptr,context.cullProjScaleY,
        context.smallObjectScreenHeight,context.cullDistanceSpherical,context.cullOrthographic};
    return renderer::EvaluateVisibility(view,{bounds.center,bounds.radius,distance})==renderer::VisibilityResult::VISIBLE;
}

}

Observation ObserveRendererDemand(const RenderViewInputs& context,GameObject& object,
    const SkinnedMeshRenderer& skin,const SceneDemandSnapshot& scene)
{
    Observation result;
    CollectRendererReasons(object,skin,scene,result);
    CollectMorphAndBakeReasons(object,skin,result);
    // 出力が要る理由の収集 (3/3): 色パスで見えるかを、レイヤー・材質スロット・カリング (視錐台と距離) から判定する。
    // 境界を確かめられなければ、見える可能性があるものとして出力を残す。
    const bool color=IsColorPassCandidate(context,object,skin) && EvaluateColorVisibility(context,object,skin,result);
    if(color) {
        result.reasons|=Bit(Reason::COLOR);
    }
    else {
        result.provisionalColorExcluded=true;
        // 診断件数のみ。現在の姿勢や GPU 入力の整合性はまだ検証していない。
        result.reasons|=Bit(Reason::UNPROVEN_BOUNDS)|Bit(Reason::INPUT_PROOF_PENDING)|Bit(Reason::MATERIAL_PROOF_PENDING);
    }
    if(skin.gpuSkinningContent.empty() || skin.skinnedBufferModel!=skin.model) {
        result.reasons|=Bit(Reason::INITIAL_OR_FAILED);
    }
    if(!scene.scopeActive) {
        result.reasons|=Bit(Reason::UNSCOPED_OR_REENTRY);
    }
    return result;
}

namespace {
thread_local GpuOutputDemandState* s_gpuDemandState = nullptr;
}

GpuOutputDemandState* FindGpuOutputDemand(const RenderViewInputs& context)
{
    auto* state = s_gpuDemandState;
    if (state && (&state->context != &context || state->cancelled || state->committed)) {
        return nullptr;
    }
    return state;
}

GpuOutputDemandState::GpuOutputDemandState(RenderViewInputs& value, renderer::RenderPassOutputs& output)
    : context(value), out(output), observer(&BeforeCallback, this)
{
}

bool GpuOutputDemandState::BeforeCallback(void* value)
{
    return static_cast<GpuOutputDemandState*>(value)->Complete();
}

bool GpuOutputDemandState::SubmitTicket(const std::shared_ptr<renderer::PreparedSkinningTicket>& ticket)
{
    const auto writes = ticket->Writes();
    const bool previouslyRecorded = !writes.empty() && writes.front().recorded;
    const bool submitted = renderer::SubmitPreparedSkinning(ticket);
    if (submitted && !previouslyRecorded) {
        out.stats.skinningDemandSubmitted += writes.size();
        out.stats.skinningDemandSkipped -= (std::min)(out.stats.skinningDemandSkipped, static_cast<uint64_t>(writes.size()));
        uint64_t vertices = 0;
        for (const auto& write : writes) {
            vertices += write.vertexCount;
        }
        skinning_cache_detail::RecordDeferredSkinningDispatches(context.resources, static_cast<uint32_t>(writes.size()), vertices);
        out.stats.skinningDispatchCount += static_cast<uint32_t>(writes.size());
        out.stats.skinningVertexCount += vertices;
    }
    return submitted;
}

namespace {

/// @brief 全 native 結果を先に確定する。同じチケットは一度だけ提出し、結果を使い回す。
/// @return すべての公開が提出に成功したか。
bool SubmitPublicationTickets(GpuOutputDemandState& state)
{
    bool success = true;
    std::array<const renderer::PreparedSkinningTicket*, 16> submittedTickets{};
    std::array<bool, 16> submittedResults{};
    size_t submittedCount = 0;
    // 全 native 結果を先に確定する。以後の所有値 COW は Logger/pump/Scene 再抽出を呼ばない。
    for (auto& publication : state.publications) {
        size_t index = 0;
        while (index < submittedCount && submittedTickets[index] != publication.ticket.get()) {
            ++index;
        }
        if (index < submittedCount) {
            publication.submitted = submittedResults[index];
        }
        else {
            publication.submitted = state.SubmitTicket(publication.ticket);
            if (submittedCount < submittedTickets.size()) {
                submittedTickets[submittedCount] = publication.ticket.get();
                submittedResults[submittedCount++] = publication.submitted;
            }
        }
        success = publication.submitted && success;
    }
    return success;
}

/// @brief 提出結果を、現在の所有者と一致する Renderer へ反映する。書き込みを確認できなければ内容シグネチャを捨てる。
void ApplyPublicationResult(GpuOutputDemandState& state, const GpuOutputDemandState::Publication& publication)
{
    auto& context = state.context;
    auto* component = context.scene.GetComponent<SkinnedMeshRenderer>(publication.owner);
    if (!component || context.scene.GetRenderSceneGeneration() != publication.generation
        || context.scene.GetComponentLifetime<SkinnedMeshRenderer>(publication.owner) != publication.lifetime
        || component->model != publication.model || component->preparedSkinning != publication.ticket) {
        return;
    }
    bool written = publication.submitted && publication.ticket->ResourceInstance() == context.resources.GetInstanceId()
        && publication.ticket->GetResourceEpoch().IsCurrent(context.resources);
    const auto writes = publication.ticket->Writes();
    for (size_t slot = 0; slot < component->SubmeshCount(); ++slot) {
        const uint32_t submesh = component->SubmeshAt(slot);
        const uint32_t row = submesh < component->preparedSkinningRows.size() ? component->preparedSkinningRows[submesh] : UINT32_MAX;
        written = written && row < writes.size() && writes[row].recorded
            && writes[row].resultingVersion > writes[row].previousVersion && publication.ticket->IsWriteCurrent(row);
    }
    component->gpuSkinnedThisFrame = written;
    component->gpuSkinningFrame = written ? context.frameCount : (std::numeric_limits<uint64_t>::max)();
    component->gpuSkinningVertexCount = written ? publication.vertices : 0;
    component->gpuSkinningDispatchCount = written ? publication.dispatches : 0;
    if (!written) {
        component->gpuSkinningContent.clear();
    }
}

}

bool GpuOutputDemandState::Complete()
{
    if (!committed) {
        cancelled = true;
        if (publications.empty()) {
            return true;
        }
    }
    const bool success = SubmitPublicationTickets(*this);
    for (const auto& publication : publications) {
        ApplyPublicationResult(*this, publication);
    }
    if (auto previous = PublishCompletedSkinningOutputs(context)) {
        retiredSnapshots.push_back(std::move(previous));
    }
    return success;
}

bool NeedsCurrentOutput(const RenderViewInputs& context, GameObject& object,
    const SkinnedMeshRenderer& skin, const AnimatorComponent* animator)
{
    // ベイク済みボーンやモーフ、表面の草描画が最新の変形を参照する場合は出力を省かない。
    if ((animator && animator->boneBake.active) || !skin.morphWeights.empty() || !skin.appliedMorphWeights.empty()) {
        return true;
    }
    const auto* fiber = object.GetComponent<FiberComponent>();
    if (fiber && fiber->m_enabled) {
        return true;
    }

    // カリングできないビューと選択・マスクの描画では、保存済み境界だけで省略を決めない。
    if (!FiniteCullingView(context) || context.selectionOutlineEnabled || !context.settings.selection.objectMaskRequests.empty()) {
        return true;
    }
    for (const auto& handle : skin.morphVertexBuffers) {
        if (handle.IsValid()) {
            return true;
        }
    }

    renderer::WorldBounds bounds;
    if (!StoredPoseBounds(object, skin, bounds)) {
        return true;
    }
    renderer::RenderObject captured;
    captured.layer = static_cast<uint32_t>(object.layer);
    captured.lodVisible = skin.lodVisible;
    captured.castShadows = skin.castShadows;
    captured.colorEligible = true;
    captured.boundsCenter = bounds.center;
    captured.boundsRadius = bounds.radius;
    // 判定が読む部品 (可視性の束・選択の状態・影と体積光の設定) だけを渡す。
    return renderer::RequiresComputedSkinning(renderer::ViewVisibility{context}, context,
        renderer::ReadPart<renderer::ShadowSettings>(context), renderer::ReadPart<renderer::VolumetricLightSettings>(context), captured);
}

GpuOutputDemandScope::GpuOutputDemandScope(RenderViewInputs& context, renderer::RenderPassOutputs& out, const renderer::IRenderer& device) : m_previous(s_gpuDemandState)
{
    s_gpuDemandState = nullptr;
    if (!renderer::GpuSkinningDemandEnabled() || m_previous
        || !renderer::SupportsCapturedSkinning(device, context.resources)) {
        return;
    }
    for (EntityID id : context.scene.GetEntities<ScriptComponent>()) {
        const auto* object = context.scene.GetGameObject(id);
        const auto* scripts = context.scene.GetComponent<ScriptComponent>(id);
        if (!object || !object->activeInHierarchy() || !scripts) {
            continue;
        }
        for (const auto& entry : scripts->scripts)
            if (entry.script && entry.script->enabled && !ManagedScriptRuntime::Instance().FindAdapter(entry.script.get())) {
                return;
            }
    }
    m_state = std::make_unique<GpuOutputDemandState>(context, out);
    s_gpuDemandState = m_state.get();
}
GpuOutputDemandScope::~GpuOutputDemandScope()
{
    s_gpuDemandState = m_previous;
}
}

}
