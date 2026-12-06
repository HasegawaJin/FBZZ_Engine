/// @file    ComponentKindParityTests.cpp
/// @brief   Component 型一覧の手書き箇所 (Registry・contract・ManagedObjectControls) の食い違いを落とす。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 型一覧は ComponentRegistry.inl・ManagedBridgeContract.inl・ManagedObjectControls.cpp・C# の 2 表に手書きされている。
/// @note 1 か所だけ足すと «保存はできるが C# から見えない» «kind はあるが Add が UNSUPPORTED» になり、実行するまで気付けない。
/// @note C# の 2 表 (NativeComponentFactory・ScriptAuthoringMetadata) は Fbzz.ManagedTests の ComponentKindTableTests が照合する。
/// @note 一覧が 1 か所の生成物になったら、このテストの表ごと削除してよい (FixList A1・J2)。
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <Engine/Scene/Scene.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/TestKit.hpp>
#include "../../../../../Engine/src/Scene/Managed/Objects/ManagedObjectControls.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {

using KindControls = scene::managed_detail::ManagedObjectControls;
using NativeKind = scene::ManagedNativeComponentKind;
using KindOp = scene::ManagedBridgeOp;
using KindStatus = scene::ManagedBridgeStatus;

/// @brief C# へ公開する 1 種別と、その種別が操作する Registry 上の型の対応。
struct ExposedKind {
    NativeKind kind;               ///< ManagedNativeComponentKind の列挙子。
    std::string_view registryName; ///< ComponentRegistry.inl に載る C++ の型名。
};

/// @brief C# へ公開しない Registry 上の型と、その理由。
struct ExcludedComponent {
    std::string_view registryName; ///< ComponentRegistry.inl に載る C++ の型名。
    std::string_view reason;       ///< 公開しない理由。
};

/// @note FBZZ_INTERNAL_COMPONENT で登録した型。Inspector・保存・手動追加の対象外で、C# にも出さない。
constexpr std::string_view kReasonInternal = "内部型 (FBZZ_INTERNAL_COMPONENT)。手動追加も C# 公開もしない";

/// @note 現状 kind が割り当てられていない型。意図した除外か未着手かはコードからは判別できない。
/// @note 公開するときは、この表から外して kExposedKinds へ移し、contract・switch・C# の 2 表へ kind を足す。
constexpr std::string_view kReasonNotExposed = "C# 未公開 (kind 未割当)。公開する場合は kind を足して kExposedKinds へ移す";

/// @brief C# へ公開する 53 種別。ManagedNativeComponentKind の 0 と 7 を除く全列挙子に当たる。
/// @see Projects/Engine/include/Engine/Scene/ManagedBridgeContract.inl ManagedNativeComponentKind
constexpr ExposedKind kExposedKinds[] = {
    {NativeKind::RIGID_BODY, "RigidBodyComponent"},
    {NativeKind::BOX_COLLIDER, "BoxColliderComponent"},
    {NativeKind::SPHERE_COLLIDER, "SphereColliderComponent"},
    {NativeKind::CAPSULE_COLLIDER, "CapsuleColliderComponent"},
    {NativeKind::ANIMATOR, "AnimatorComponent"},
    {NativeKind::AUDIO_SOURCE, "AudioSourceComponent"},
    {NativeKind::CAMERA, "CameraComponent"},
    {NativeKind::NAV_MESH_AGENT, "NavMeshAgentComponent"},
    {NativeKind::CHARACTER_CONTROLLER, "CharacterControllerComponent"},
    {NativeKind::UI_TEXT, "UIText"},
    {NativeKind::UI_IMAGE, "UIImage"},
    {NativeKind::UI_BUTTON, "UIButton"},
    {NativeKind::UI_CANVAS, "UICanvas"},
    {NativeKind::CYLINDER_COLLIDER, "CylinderColliderComponent"},
    {NativeKind::AABB_COLLIDER, "AabbColliderComponent"},
    {NativeKind::MESH_COLLIDER, "MeshColliderComponent"},
    {NativeKind::CONVEX_HULL_COLLIDER, "ConvexHullColliderComponent"},
    {NativeKind::TERRAIN_COLLIDER, "TerrainColliderComponent"},
    {NativeKind::UI_SLIDER, "UISlider"},
    {NativeKind::UI_TOGGLE, "UIToggle"},
    {NativeKind::UI_SCROLL_VIEW, "UIScrollView"},
    {NativeKind::UI_TEXT_FIELD, "UIInputField"},
    {NativeKind::UI_CANVAS_GROUP, "UICanvasGroup"},
    {NativeKind::UI_DRAGGABLE, "UIDragSource"},
    {NativeKind::UI_DROP_TARGET, "UIDropTarget"},
    {NativeKind::LIGHT, "LightComponent"},
    {NativeKind::PARTICLE_SYSTEM, "ParticleEmitter"},
    {NativeKind::MATERIAL, "MaterialComponent"},
    {NativeKind::VFX, "VFXComponent"},
    {NativeKind::SEQUENCE, "SequencePlayerComponent"},
    {NativeKind::TERRAIN, "TerrainComponent"},
    {NativeKind::WATER, "WaterComponent"},
    {NativeKind::JOINT, "JointComponent"},
    {NativeKind::LINE_RENDERER, "LineRendererComponent"},
    {NativeKind::SPRITE_RENDERER, "SpriteRendererComponent"},
    {NativeKind::SORTING_GROUP, "SortingGroupComponent"},
    {NativeKind::TRAIL, "TrailComponent"},
    {NativeKind::MESH_TRAIL, "MeshTrailComponent"},
    {NativeKind::MESH_RENDERER, "MeshRenderer"},
    {NativeKind::SKINNED_MESH_RENDERER, "SkinnedMeshRenderer"},
    {NativeKind::MOTION_WARP, "MotionWarpComponent"},
    {NativeKind::IK_SOLVER, "IKSolverComponent"},
    {NativeKind::RAGDOLL, "RagdollComponent"},
    {NativeKind::SPRING_BONE, "SpringBoneComponent"},
    {NativeKind::UI_ANIMATOR, "UIAnimator"},
    {NativeKind::NAV_MESH_PATROL, "NavMeshPatrolComponent"},
    {NativeKind::SPLINE_FOLLOWER, "SplineFollowerComponent"},
    {NativeKind::CAMERA_SHAKE, "CameraShakeComponent"},
    {NativeKind::VIRTUAL_CAMERA, "VirtualCameraComponent"},
    {NativeKind::AUDIO_MIXER_SEND, "AudioMixerSendComponent"},
    {NativeKind::FLOW_FIELD, "FlowField"},
    {NativeKind::INSTANCED_MESH, "InstancedMeshComponent"},
    {NativeKind::WHEEL_COLLIDER, "WheelColliderComponent"},
};

/// @brief Registry に型を持たない kind。
/// @note TRANSFORM は GameObject 組み込みの Transform で、Registry に載らない。
/// @note UI は旧 aggregate UI の予約番号。UI は所有者サービスであり Component ではない。
constexpr NativeKind kKindsWithoutRegistryType[] = {NativeKind::TRANSFORM, NativeKind::UI};

/// @brief C# へ公開しない Registry 上の型 (60 件)。
/// @note Registry に型を足したら、公開するなら kExposedKinds、しないならここへ理由つきで載せる。
constexpr ExcludedComponent kExcludedComponents[] = {
    {"VolumeComponent", kReasonNotExposed},
    {"AudioListenerComponent", kReasonNotExposed},
    {"LODGroupComponent", kReasonNotExposed},
    {"SkyRenderer", kReasonNotExposed},
    {"SunMoonRenderer", kReasonNotExposed},
    {"BoneComponent", kReasonInternal},
    {"UILayoutGroup", kReasonNotExposed},
    {"ScriptComponent", kReasonInternal},
    {"DecalComponent", kReasonNotExposed},
    {"TerrainGridComponent", kReasonNotExposed},
    {"VolumetricCloudComponent", kReasonNotExposed},
    {"LifetimeComponent", kReasonNotExposed},
    {"NavMeshSurfaceComponent", kReasonNotExposed},
    {"NavMeshModifierComponent", kReasonNotExposed},
    {"NavMeshOffMeshLinkComponent", kReasonNotExposed},
    {"NavMeshSensorComponent", kReasonNotExposed},
    {"EnvironmentLightComponent", kReasonNotExposed},
    {"ReflectionProbeComponent", kReasonNotExposed},
    {"PostProcessVolumeComponent", kReasonNotExposed},
    {"VFXScreenEffect", kReasonNotExposed},
    {"VFXCameraShake", kReasonNotExposed},
    {"VFXTimeScale", kReasonNotExposed},
    {"BillboardComponent", kReasonNotExposed},
    {"ProjectorComponent", kReasonNotExposed},
    {"SocketAttachmentComponent", kReasonNotExposed},
    {"TransformConstraintComponent", kReasonNotExposed},
    {"SplineComponent", kReasonNotExposed},
    {"CameraFollowComponent", kReasonNotExposed},
    {"CameraBlendComponent", kReasonNotExposed},
    {"UIMask", kReasonNotExposed},
    {"UIEventTrigger", kReasonNotExposed},
    {"AudioReverbZoneComponent", kReasonNotExposed},
    {"AudioOcclusionComponent", kReasonNotExposed},
    {"BehaviorTreeComponent", kReasonNotExposed},
    {"WeatherComponent", kReasonNotExposed},
    {"ProceduralMeshComponent", kReasonInternal},
    {"VFXElement", kReasonNotExposed},
    {"VFXLightEnvelope", kReasonNotExposed},
    {"VFXTransformEnvelope", kReasonNotExposed},
    {"VFXMaterialEnvelope", kReasonNotExposed},
    {"VFXDecalEnvelope", kReasonNotExposed},
    {"VFXAudioEnvelope", kReasonNotExposed},
    {"VFXBeamComponent", kReasonNotExposed},
    {"UIContentSizeFitter", kReasonNotExposed},
    {"UINavigation", kReasonNotExposed},
    {"VFXLineComponent", kReasonNotExposed},
    {"FiberComponent", kReasonNotExposed},
    {"ClothComponent", kReasonNotExposed},
    {"FiberInteractorComponent", kReasonNotExposed},
    {"LightProbeVolumeComponent", kReasonNotExposed},
    {"WaterZoneComponent", kReasonNotExposed},
    {"TargetPointComponent", kReasonNotExposed},
    {"WaterExclusionComponent", kReasonNotExposed},
    {"WorldPartitionComponent", kReasonNotExposed},
    {"WorldPcgVolumeComponent", kReasonNotExposed},
    {"WorldPcgGeneratedComponent", kReasonNotExposed},
    {"WorldBiomeVolumeComponent", kReasonNotExposed},
    {"WorldHlodSourceComponent", kReasonNotExposed},
    {"WaterfallComponent", kReasonNotExposed},
    {"WaterfallPart", kReasonInternal},
};

/// @brief ComponentRegistry.inl を X-macro で展開した型名 (識別子そのもの) の一覧。
#define FBZZ_COMPONENT_ENTRY(Kind, Type, ...) #Type,
#define FBZZ_COMPONENT_FIRST FBZZ_COMPONENT_ENTRY
constexpr std::string_view kRegistryTypeIdentifiers[] = {
#include <Engine/Scene/Components/ComponentRegistry.inl>
};
#undef FBZZ_COMPONENT_FIRST
#undef FBZZ_COMPONENT_ENTRY

/// @brief Registry 全型の serializedName を登録順に集める。
/// @return 登録順の serializedName。
std::vector<std::string> RegisteredNames()
{
    std::vector<std::string> names;
    scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
        names.emplace_back(Registration::serializedName);
    });
    return names;
}

/// @brief 登録名の型が Internal カテゴリかを返す。
/// @param[in] name Registry の serializedName。
/// @return Internal なら true。登録が無い名前は false。
bool IsInternalCategory(std::string_view name)
{
    bool internal = false;
    scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
        if (std::string_view(Registration::serializedName) != name) {
            return;
        }
        internal = Registration::category == scene::ComponentCategory::Internal;
    });
    return internal;
}

/// @brief 登録名の型の Component を GameObject が持っているかを返す。
/// @param[in] object 調べる GameObject。
/// @param[in] name Registry の serializedName。
/// @return 持っていれば true。
bool HasRegisteredComponent(scene::GameObject& object, std::string_view name)
{
    bool found = false;
    scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
        if (std::string_view(Registration::serializedName) != name) {
            return;
        }
        found = object.GetComponent<T>() != nullptr;
    });
    return found;
}

} // namespace

class ComponentKindParityTest : public testkit::EngineFixture {
protected:
    scene::Scene m_scene; ///< GameObject を作る Scene。
};

/// @brief X-macro の型識別子と Registry の serializedName が同じ集合で、重複もない。
TEST_F(ComponentKindParityTest, RegistryNamesMatchTypeIdentifiersWithoutDuplicates)
{
    const std::vector<std::string> names = RegisteredNames();
    const std::set<std::string> uniqueNames(names.begin(), names.end());
    EXPECT_EQ(uniqueNames.size(), names.size()) << "Registry に同じ serializedName が複数ある";
    std::set<std::string> identifiers;
    for (const std::string_view identifier : kRegistryTypeIdentifiers) {
        identifiers.emplace(identifier);
    }
    for (const std::string& name : uniqueNames) {
        EXPECT_TRUE(identifiers.contains(name)) << name << " は serializedName だけにあり、型識別子と一致しない";
    }
    for (const std::string& identifier : identifiers) {
        EXPECT_TRUE(uniqueNames.contains(identifier)) << identifier << " は型識別子だけにあり、serializedName と一致しない";
    }
}

/// @brief Registry の全型が、公開表か除外表のどちらか一方にちょうど 1 回載る。
TEST_F(ComponentKindParityTest, EveryRegisteredComponentIsExposedOrExcludedExactlyOnce)
{
    std::map<std::string, int> useCounts;
    for (const std::string& name : RegisteredNames()) {
        useCounts[name] = 0;
    }
    for (const ExposedKind& entry : kExposedKinds) {
        const auto found = useCounts.find(std::string(entry.registryName));
        if (found == useCounts.end()) {
            ADD_FAILURE() << "公開表の " << entry.registryName << " が Registry に無い (型の削除・改名に表が追従していない)";
            continue;
        }
        ++found->second;
    }
    for (const ExcludedComponent& entry : kExcludedComponents) {
        const auto found = useCounts.find(std::string(entry.registryName));
        if (found == useCounts.end()) {
            ADD_FAILURE() << "除外表の " << entry.registryName << " が Registry に無い (型の削除・改名に表が追従していない)";
            continue;
        }
        ++found->second;
    }
    for (const auto& [name, count] : useCounts) {
        EXPECT_NE(count, 0) << name << " が公開表にも除外表にも無い。C# に公開するなら kind を足して kExposedKinds へ、しないなら kExcludedComponents へ理由つきで載せる";
        EXPECT_LE(count, 1) << name << " が公開表と除外表、または同じ表に重複して載っている";
    }
}

/// @brief 公開表と Registry に型を持たない kind で、contract の 0 から COUNT 未満までを過不足なく覆う。
TEST_F(ComponentKindParityTest, ExposedKindsCoverTheContractWithoutGapsOrOverlap)
{
    const uint32_t count = static_cast<uint32_t>(NativeKind::COUNT);
    std::set<uint32_t> covered;
    for (const ExposedKind& entry : kExposedKinds) {
        const bool inserted = covered.insert(static_cast<uint32_t>(entry.kind)).second;
        EXPECT_TRUE(inserted) << entry.registryName << " の kind " << static_cast<uint32_t>(entry.kind) << " が公開表で重複している";
    }
    for (const NativeKind kind : kKindsWithoutRegistryType) {
        const bool inserted = covered.insert(static_cast<uint32_t>(kind)).second;
        EXPECT_TRUE(inserted) << "Registry に型を持たない kind " << static_cast<uint32_t>(kind) << " が公開表と重複している";
    }
    for (uint32_t kind = 0; kind < count; ++kind) {
        EXPECT_TRUE(covered.contains(kind)) << "contract の kind " << kind << " がどの表にも無い";
    }
    EXPECT_EQ(covered.size(), static_cast<size_t>(count)) << "表に contract の範囲外の kind がある";
}

/// @brief Internal カテゴリの型だけが「内部型」理由で除外され、公開表には Internal の型が無い。
TEST_F(ComponentKindParityTest, OnlyInternalComponentsUseTheInternalReason)
{
    for (const ExcludedComponent& entry : kExcludedComponents) {
        EXPECT_EQ(IsInternalCategory(entry.registryName), entry.reason == kReasonInternal)
            << entry.registryName << " の除外理由と Registry のカテゴリ (Internal か) が食い違う";
    }
    for (const ExposedKind& entry : kExposedKinds) {
        EXPECT_FALSE(IsInternalCategory(entry.registryName)) << entry.registryName << " は Internal なのに C# へ公開されている";
    }
}

/// @brief ManagedObjectControls が公開表のすべての kind を、表の型へ追加・照会・除去できる。
/// @note switch の kind と型の取り違え、case の欠落、FlushScriptRemovals 側の除去漏れをここで拾う。
TEST_F(ComponentKindParityTest, ManagedObjectControlsAddsReadsAndRemovesEveryExposedKind)
{
    for (const ExposedKind& entry : kExposedKinds) {
        SCOPED_TRACE(std::string(entry.registryName));
        auto& object = m_scene.CreateGameObject();
        const uint32_t kind = static_cast<uint32_t>(entry.kind);
        bool exists = false;
        uint64_t lifetime = 0;
        ASSERT_EQ(KindControls::Component(object, kind, KindOp::COMPONENT_ADD, exists, &lifetime), KindStatus::OK);
        EXPECT_TRUE(exists);
        EXPECT_NE(lifetime, 0U);
        EXPECT_TRUE(HasRegisteredComponent(object, entry.registryName));
        exists = false;
        ASSERT_EQ(KindControls::Component(object, kind, KindOp::COMPONENT_READ, exists), KindStatus::OK);
        EXPECT_TRUE(exists);
        ASSERT_EQ(KindControls::Component(object, kind, KindOp::COMPONENT_REMOVE, exists), KindStatus::OK);
        KindControls::FlushScriptRemovals(m_scene);
        EXPECT_FALSE(HasRegisteredComponent(object, entry.registryName));
    }
}

/// @brief Registry に型を持たない kind と contract の範囲外 kind は、Component を追加できない。
TEST_F(ComponentKindParityTest, KindsWithoutRegistryTypeCannotAddComponents)
{
    auto& object = m_scene.CreateGameObject();
    bool exists = false;
    EXPECT_EQ(KindControls::Component(object, static_cast<uint32_t>(NativeKind::TRANSFORM), KindOp::COMPONENT_REMOVE, exists), KindStatus::UNSUPPORTED);
    EXPECT_EQ(KindControls::Component(object, static_cast<uint32_t>(NativeKind::UI), KindOp::COMPONENT_ADD, exists), KindStatus::UNSUPPORTED);
    EXPECT_EQ(KindControls::Component(object, static_cast<uint32_t>(NativeKind::COUNT), KindOp::COMPONENT_ADD, exists), KindStatus::UNSUPPORTED);
}

} // namespace fbzz::tests
